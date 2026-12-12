// Split Flap Display
// Morgan Manly 02/16/2025
// Jordan Hoff 03/25/2025
// Thom Koopman 03/30/2025

// Enjoy :)
#include "JsonSettings.h"
#include "SplitFlapDisplay.h"
#include "SplitFlapWebServer.h"

#include <Arduino.h>
#include <WiFiClient.h>

// clang-format off
JsonSettings settings = JsonSettings("config", {
    // General Settings
    {"name", JsonSetting("My Display")},
    {"mdns", JsonSetting("splitflap")},
    {"otaPass", JsonSetting("")},
    {"timezone", JsonSetting("UTC0")},
    {"dateFormat", JsonSetting("{dd}-{mm}-{yy}")},
    {"timeFormat", JsonSetting("{HH}:{mm}")},
    // Wifi Settings
    {"ssid", JsonSetting("")},
    {"password", JsonSetting("")},
    // Hardware Settings
    {"moduleCount", JsonSetting(8)},
    {"moduleAddresses", JsonSetting({0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27})},
    {"magnetPosition", JsonSetting(730)},
    {"moduleOffsets", JsonSetting({0, 0, 0, 0, 0, 0, 0, 0})},
    {"displayOffset", JsonSetting(0)},
    {"sdaPin", JsonSetting(8)},
    {"sclPin", JsonSetting(9)},
    {"i2cClock", JsonSetting(100000)}, // PCF8574 is specified for 100 kHz max
    {"powerSave", JsonSetting(0)},     // 1 = WiFi modem sleep + 80 MHz CPU
    // URL Polling (mode 7)
    {"pollUrl", JsonSetting("")},
    {"pollInterval", JsonSetting(300)}, // seconds
    {"pollAlign", JsonSetting(1)},      // 0 = left, 1 = center, 2 = right
    {"stepsPerRot", JsonSetting(2048)},
    {"maxVel", JsonSetting(15.0f)},
    {"charset", JsonSetting(37)},
    // Operational States
    {"mode", JsonSetting(0)}
});
// clang-format on

SplitFlapDisplay display(settings);
SplitFlapWebServer webServer(settings);

// URL polling (mode 7)
unsigned long lastUrlPoll = 0;
bool urlPollDue = true; // fetch immediately when the mode is (re)activated or the URL changes
String lastPolledUrl = "";
int lastLoopMode = -1;

void setup() {
    // put your setup code here, to run once:
    Serial.begin(SERIAL_SPEED);

    // first thing: switch off all stepper coils (PCF8574 outputs are HIGH after power-up)
    settings.init();
    display.releaseMotorsEarly();

    // power save: lower CPU clock (80 MHz is the minimum that still allows WiFi)
    if (settings.getInt("powerSave")) {
        setCpuFrequencyMhz(80);
    }
    Serial.printf("Power save: %s, CPU %u MHz\n", settings.getInt("powerSave") ? "on" : "off", getCpuFrequencyMhz());

#ifdef STARTUP_DELAY
    delay(STARTUP_DELAY);
#endif

    Serial.println("Init Web Server");
    webServer.init();

    if (! webServer.connectToWifi()) {
        webServer.startAccessPoint();
        webServer.enableOta();
        webServer.startMDNS();
        webServer.startWebServer();

        display.init();
        display.homeToString("");

        if (display.getNumModules() == 8) {
            display.writeString("Wifi Err");
        } else {
            display.writeChar('X');
        }
    } else {
        webServer.enableOta();
        webServer.startMDNS();
        webServer.startWebServer();

        display.init();

        display.homeToString("OK");
        delay(250);
        display.writeString("");
    }
}

void loop() {
    // check what mode the display is in, this value is updated by the web server
    int mode = webServer.getMode();
    if (mode != lastLoopMode) {
        lastLoopMode = mode;
        urlPollDue = true; // switching to URL mode shows the current value right away
    }

    switch (mode) {
        case 0: singleInputMode(); break;
        case 1: multiInputMode(); break;
        case 2: dateMode(); break;
        case 3: timeMode(); break;
        case 4: break;
        case 5: randomTest(); break;
        case 7: urlMode(); break;
        default: break;
    }

    webServer.handleOta();
    checkConnection();

    reconnectIfNeeded();

    webServer.checkRebootRequired();
    yield();
}

void singleInputMode() {
    String userInput = webServer.getInputString();
    if (userInput != webServer.getWrittenString()) {
        display.writeString(userInput, MAX_RPM, webServer.getCentering());
        webServer.setWrittenString(userInput);
    }
}

void multiInputMode() {
    if (millis() - webServer.getLastSwitchMultiTime() > webServer.getMultiWordDelay()) {
        // get user input, extract correct word from index using webserver counter, and display
        String userInput = webServer.getMultiInputString();
        String currWord = extractFromCSV(userInput, webServer.getMultiWordCurrentIndex());
        if (currWord != webServer.getWrittenString()) {
            display.writeString(currWord, MAX_RPM, webServer.getCentering());
            webServer.setWrittenString(currWord);
        }
        webServer.setLastSwitchMultiTime(millis());
        webServer.setMultiWordCurrentIndex((webServer.getMultiWordCurrentIndex() + 1) % (webServer.getNumMultiWords()));
    }
}

void dateMode() {
    if (millis() - webServer.getLastCheckDateTime() > webServer.getDateCheckInterval()) {
        webServer.setLastCheckDateTime(millis());

        String format = settings.getString("dateFormat");
        String strftimeFormat = convertToStrftime(format);
        String result = renderDate(strftimeFormat);

        if (result.length() <= display.getNumModules() && result != webServer.getWrittenString()) {
            display.writeString(result, MAX_RPM);
            webServer.setWrittenString(result);
        }
    }
}

void timeMode() {
    if (millis() - webServer.getLastCheckDateTime() > webServer.getDateCheckInterval()) {
        webServer.setLastCheckDateTime(millis());

        // Get user-friendly format from settings (fallback to "HH:mm")
        String userFormat = settings.getString("timeFormat").length() > 0 ? settings.getString("timeFormat") : "HH:mm";

        // Convert to strftime-compatible format
        String strftimeFormat = convertToStrftime(userFormat);
        String result = renderTime(strftimeFormat);

        // Write to display if it changed
        if (result != webServer.getWrittenString()) {
            display.writeString(result, MAX_RPM);
            webServer.setWrittenString(result);
        }
    }
}

// Mode 7: periodically fetch a string from a URL (e.g. a Homematic system variable via XML-API / script call)
// and show it. Supported responses: Homematic "<ret>value</ret>" XML, a quoted string or plain text.
// Errors are shown on the display:
//   E<code>  HTTP status other than 200, e.g. E404
//   ERR1     the payload can't be shown (empty, "null", too long, unsupported characters, broken <ret>)
//   ERR0     any other error (no URL, no WiFi, invalid URL, connection failed, timeout)
const char *URL_ERR_OTHER = "ERR0";
const char *URL_ERR_PAYLOAD = "ERR1";

// Minimal HTTP/1.0 GET (plain http only, keeps the firmware small compared to HTTPClient + TLS).
// Returns the text to display: either the value or one of the error codes above.
String fetchUrl(const String &url) {
    if (url.length() == 0) {
        Serial.println("URL poll: no URL configured");
        return URL_ERR_OTHER;
    }
    if (WiFi.status() != WL_CONNECTED) {
        Serial.println("URL poll: WiFi not connected");
        return URL_ERR_OTHER;
    }
    if (! url.startsWith("http://")) {
        Serial.println("URL poll: only http:// URLs are supported");
        return URL_ERR_OTHER;
    }

    // split http://host[:port]/path
    String rest = url.substring(7);
    int slash = rest.indexOf('/');
    String hostPort = slash >= 0 ? rest.substring(0, slash) : rest;
    String path = slash >= 0 ? rest.substring(slash) : "/";
    String host = hostPort;
    uint16_t port = 80;
    int colon = hostPort.indexOf(':');
    if (colon >= 0) {
        host = hostPort.substring(0, colon);
        port = hostPort.substring(colon + 1).toInt();
    }
    if (host.length() == 0 || port == 0) {
        Serial.println("URL poll: invalid URL " + url);
        return URL_ERR_OTHER;
    }
    path.replace(" ", "%20");
    path.replace("\"", "%22");

    WiFiClient client;
    client.setTimeout(3); // seconds
    if (! client.connect(host.c_str(), port, 3000)) {
        Serial.println("URL poll: connection to " + hostPort + " failed");
        return URL_ERR_OTHER;
    }
    client.print("GET " + path + " HTTP/1.0\r\nHost: " + host + "\r\nConnection: close\r\n\r\n");

    // status line, e.g. "HTTP/1.1 200 OK"
    String status = client.readStringUntil('\n');
    if (! status.startsWith("HTTP/")) {
        Serial.println("URL poll: no valid HTTP response");
        client.stop();
        return URL_ERR_OTHER;
    }
    int httpCode = status.substring(status.indexOf(' ') + 1).toInt();
    if (httpCode != 200) {
        Serial.printf("URL poll: HTTP error %d\n", httpCode);
        client.stop();
        return httpCode > 0 ? "E" + String(httpCode) : String(URL_ERR_OTHER);
    }

    // headers: only Content-Length is of interest (lets us stop reading without waiting for the close)
    int contentLength = -1;
    while (client.connected() || client.available()) {
        String line = client.readStringUntil('\n');
        if (line == "\r" || line.length() == 0) {
            break;
        }
        line.toLowerCase();
        if (line.startsWith("content-length:")) {
            contentLength = line.substring(15).toInt();
        }
    }

    String payload;
    bool timedOut = contentLength != 0; // Content-Length: 0 -> nothing to read
    unsigned long start = millis();
    while (timedOut && millis() - start < 3000) {
        if (client.available()) {
            payload += (char) client.read();
            if (payload.length() > 2048) {
                Serial.println("URL poll: response too long");
                client.stop();
                return URL_ERR_PAYLOAD;
            }
            if (contentLength >= 0 && (int) payload.length() >= contentLength) {
                timedOut = false; // complete according to Content-Length
                break;
            }
        } else if (! client.connected()) {
            timedOut = false; // server closed the connection: response complete
            break;
        } else {
            delay(1);
        }
    }
    client.stop();
    if (timedOut) {
        Serial.println("URL poll: timeout while reading the response");
        return URL_ERR_OTHER;
    }

    // Homematic XML-API / script response: <xml>...<ret>value</ret></xml>
    int retStart = payload.indexOf("<ret>");
    if (retStart >= 0) {
        int retEnd = payload.indexOf("</ret>", retStart);
        if (retEnd < 0) {
            Serial.println("URL poll: <ret> without </ret> in response");
            return URL_ERR_PAYLOAD;
        }
        payload = payload.substring(retStart + 5, retEnd);
    }

    payload.trim();
    // strip surrounding quotes, e.g. "128"
    if (payload.length() >= 2 && payload.startsWith("\"") && payload.endsWith("\"")) {
        payload = payload.substring(1, payload.length() - 1);
    }
    Serial.println("URL poll: value \"" + payload + "\"");

    if (payload.length() == 0 || payload.equalsIgnoreCase("null")) {
        Serial.println("URL poll: empty value");
        return URL_ERR_PAYLOAD;
    }
    if (payload.length() > (unsigned int) display.getNumModules()) {
        Serial.printf("URL poll: value longer than %d modules\n", display.getNumModules());
        return URL_ERR_PAYLOAD;
    }
    if (! display.canDisplay(payload)) {
        Serial.println("URL poll: value contains characters missing in the character set");
        return URL_ERR_PAYLOAD;
    }
    return payload;
}

String alignForDisplay(const String &str, int align) {
    int numModules = display.getNumModules();
    String result = str.substring(0, numModules);
    if (align == 2) { // right
        while (result.length() < numModules) {
            result = " " + result;
        }
    }
    return result; // left / center are handled by writeString()
}

void urlMode() {
    String url = settings.getString("pollUrl");
    if (url != lastPolledUrl) {
        urlPollDue = true;
    }

    unsigned long interval = constrain(settings.getInt("pollInterval"), 5, 86400) * 1000UL;
    if (! urlPollDue && millis() - lastUrlPoll < interval) {
        return;
    }
    urlPollDue = false;
    lastUrlPoll = millis();
    lastPolledUrl = url;

    String value = fetchUrl(url);

    int align = settings.getInt("pollAlign");
    String result = alignForDisplay(value, align);
    if (result != webServer.getWrittenString()) {
        display.writeString(result, MAX_RPM, align == 1);
        webServer.setWrittenString(result);
    }
}

void randomTest() {
    display.testRandom();
    delay(2500);
}

void checkConnection() {
    if (millis() - webServer.getLastCheckWifiTime() >
        webServer.getWifiCheckInterval()) { // check wifi to see if disconnected
        webServer.checkWiFi();
        webServer.setLastCheckWifiTime(millis());
    }
}

void reconnectIfNeeded() {
    if (webServer.getAttemptReconnect()) { // check if the device should attempt reconnection to wifi
        webServer.setAttemptReconnect(false);
        display.writeString("");
        if (! webServer.connectToWifi()) {
            webServer.startAccessPoint();
            webServer.enableOta();
            webServer.endMDNS();
            webServer.startMDNS();
            display.writeChar('X');
        } else {
            webServer.enableOta();
            webServer.endMDNS();
            webServer.startMDNS();
            display.writeString("OK");
            webServer.setWrittenString("OK");
            delay(500);
            display.writeString("");
            webServer.setWrittenString("");
        }
    }
}

String extractFromCSV(String str, int index) {
    int startIndex = 0;
    int endIndex = str.length();

    int commaCount = 0;
    for (int i = 0; i < str.length(); i++) {
        if (str[i] == ',') {
            commaCount++;
            if (commaCount == index) {
                startIndex = i + 1; // skip past the comma
            } else if (commaCount == index + 1) {
                endIndex = i;
            }
        }
    }

    return str.substring(startIndex, endIndex);
}

String renderDate(const String &format) {
    char buf[64];
    time_t now = time(nullptr);
    struct tm *timeinfo = localtime(&now);

    strftime(buf, sizeof(buf), format.c_str(), timeinfo);

    return trimToModuleCount(String(buf), display.getNumModules());
}

String renderTime(const String &format) {
    char buf[64];
    time_t now = time(nullptr);
    struct tm *timeinfo = localtime(&now);

    strftime(buf, sizeof(buf), format.c_str(), timeinfo);

    return trimToModuleCount(String(buf), display.getNumModules());
}

String trimToModuleCount(const String &str, int maxLen) {
    return str.length() > maxLen ? str.substring(0, maxLen) : str;
}

String convertToStrftime(String userFormat) {
    struct FormatToken
    {
        const char *token;
        const char *strftime;
    };

    FormatToken tokens[] = {
        // Date formats
        {"{yyyy}", "%Y"}, // 4-digit year (e.g. 2025)
        {"{dddd}", "%A"}, // Full weekday name (e.g. Monday)
        {"{mmmm}", "%B"}, // Full month name (e.g. January)
        {"{ddd}", "%a"},  // Abbreviated weekday name (e.g. Mon)
        {"{mmm}", "%b"},  // Abbreviated month name (e.g. Apr)
        {"{dd}", "%d"},   // 2-digit day of month, zero-padded (01–31)
        {"{mm}", "%m"},   // 2-digit month number, zero-padded (01–12)
        {"{yy}", "%y"},   // 2-digit year (e.g. 25)
        {"{ww}", "%V"},   // ISO 8601 week number (01–53)
        {"{D}", "%j"},    // Day of the year (001–366)

        // Time formats
        {"{HH}", "%H"},   // Hours (24-hour clock, 00–23)
        {"{hh}", "%I"},   // Hours (12-hour clock, 01–12)
        {"{MM}", "%M"},   // Minutes (00–59)
        {"{AMPM}", "%p"}, // AM or PM
    };

    for (auto &t : tokens) {
        userFormat.replace(t.token, t.strftime);
    }

    return userFormat;
}
