#pragma once

#include <Arduino.h>
#include <Wire.h>

class SplitFlapModule {
  public:
    // Constructor declarationS
    SplitFlapModule(); // default constructor required to allocate memory for
    // SplitFlapDisplay class
    SplitFlapModule(uint8_t I2Caddress, int stepsPerFullRotation, int stepOffset, int magnetPos, int charSetSize);

    void init();

    void step(bool updatePosition = true);                   // step motor
    void stop();                                             // write all motor input pins to low
    void start();                                            // re-energize coils to last position, not stepping motor

    int getMagnetPosition() const { return magnetPosition; } // position where magnet is detected
    int getCharPosition(char inputChar);                     // get integer position given single character
    bool hasChar(char inputChar) const;                      // true if the character is on the flaps
    int getPosition() const { return position; }             // get integer position
    int getCharsetSize() const { return numChars; }          // getter for charset size

    bool readHallEffectSensor();                             // return the value read by the hall effect
    // sensor
    void magnetDetected() {
        position = magnetPosition;
    } // update position to magnetposition, called when magnet is detected

    bool getHasErrored() const { return hasErrored; }

  private:
    uint8_t address;                // i2c address of module
    int position;                   // character drum position
    int stepNumber;                 // current position in the stepping order, to make motor move
    int stepsPerRot;                // number of steps per rotation
    bool hasErrored = false;        // flag to indicate if an error has occurred

    void writeIO(uint8_t data);     // write to motor in pins

    int magnetPosition;             // altered by offsets

    // PCF8574 pin mapping:
    //   P7..P4 -> ULN2003 IN1..IN4
    //   P0     <- hall effect sensor output
    //   P1..P3 unused
    static const uint8_t IDLE_STATE = 0x0F; // P0..P3 HIGH (quasi-bidirectional -> usable as input), coils off
    static const uint8_t COIL_MASK = 0xF0;  // P4..P7
    static const uint8_t HALL_BIT = 0;      // P0
    static const uint8_t stepPattern[4];    // coil patterns for full stepping (two-phase on)

    const char *chars;              // pointer to active character set
    int charPositions[48];          // support up to 48 characters
    int numChars;                   // current number of characters
    int charSetSize;

    static const char StandardChars[37];
    static const char ExtendedChars[48];
};

// PCF8574 pins
// P7 -> IN1
// P6 -> IN2
// P5 -> IN3
// P4 -> IN4
// P0 <- Hall effect sensor OUT
