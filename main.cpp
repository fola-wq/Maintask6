/*
 *AFOLARIN AINA
 * Main Task 6 — Smart Home Alarm System with I2C LCD (PCF8574)
 */

#include "mbed.h"
#include "arm_book_lib.h"
#include <cstring>
#include <cstdio>

// =============================================================================
// Configuration
// =============================================================================
#define DEACTIVATION_CODE   "20059"
#define CODE_LENGTH         5

// Safe limits
#define TEMP_LIMIT_C        55.0f
#define GAS_LIMIT_FRAC      0.6f  

#define LM35_SCALE          280.0f

// =============================================================================
// Hardware
// =============================================================================
// Sensors / actuators
AnalogIn         lm35(A1);
AnalogIn         gasSensor(A2);
AnalogIn         pot(A0);
DigitalInOut     buzzer(PE_10);
UnbufferedSerial uart(USBTX, USBRX, 115200);

// I2C for PCF8574 LCD backpack
I2C              i2c(PB_9, PB_8);   // SDA, SCL (I2C1 on Nucleo)
// PCF8574 default 7-bit address when A2=A1=A0=0 → write addr = 0x4E (8-bit)
#define PCF8574_ADDR        0x4E

// Keypad
BusOut  kRows(PB_3, PB_5, PC_7, PA_15);
BusIn   kCols(PB_12, PB_13, PB_15, PC_6);

// =============================================================================
// PCF8574 → HD44780 pin mapping (standard backpack wiring)
// =============================================================================
// Bit: 7=D7  6=D6  5=D5  4=D4  3=BL  2=EN  1=RW  0=RS
#define LCD_RS  0x01
#define LCD_RW  0x02
#define LCD_EN  0x04
#define LCD_BL  0x08   // backlight — keep ON always
#define LCD_D4  0x10
#define LCD_D5  0x20
#define LCD_D6  0x40
#define LCD_D7  0x80

// =============================================================================
// Global state
// =============================================================================
bool alarmActive   = false;
char codeBuffer[CODE_LENGTH + 1] = {};
int  codeIndex     = 0;
bool flag1min      = false;
char printBuf[64];

float currentTemp  = 0.0f;
float currentGas   = 0.0f;

Ticker minuteTicker;

// =============================================================================
// PCF8574 / LCD driver
// =============================================================================
void pcfWrite(uint8_t data) {
    // Always keep backlight ON
    data |= LCD_BL;
    i2c.write(PCF8574_ADDR, (char*)&data, 1);
}

void lcdPulseEnable(uint8_t data) {
    pcfWrite(data | LCD_EN);
    wait_us(1);
    pcfWrite(data & ~LCD_EN);
    wait_us(50);
}

// Send one nibble (upper 4 bits of 'data' go to D7-D4)
void lcdWriteNibble(uint8_t nibble, uint8_t rs) {
    uint8_t out = (nibble & 0xF0) | rs;   // rs = LCD_RS or 0
    lcdPulseEnable(out);
}

void lcdSendByte(uint8_t byte, uint8_t rs) {
    lcdWriteNibble(byte & 0xF0, rs);          // high nibble
    lcdWriteNibble((byte << 4) & 0xF0, rs);   // low nibble
    wait_us(50);
}

void lcdCmd(uint8_t cmd) {
    lcdSendByte(cmd, 0);
    if (cmd <= 0x03) wait_us(2000);   // clear / home takes longer
    else             wait_us(50);
}

void lcdChar(char c) {
    lcdSendByte((uint8_t)c, LCD_RS);
}

void lcdInit() {
    ThisThread::sleep_for(50ms);

    // 4-bit init sequence per HD44780 datasheet
    lcdWriteNibble(0x30, 0); ThisThread::sleep_for(5ms);
    lcdWriteNibble(0x30, 0); wait_us(150);
    lcdWriteNibble(0x30, 0); wait_us(150);
    lcdWriteNibble(0x20, 0); wait_us(150);   // switch to 4-bit

    lcdCmd(0x28);   // 4-bit, 2 lines, 5×8 font
    lcdCmd(0x0C);   // display ON, cursor OFF, blink OFF
    lcdCmd(0x06);   // entry mode: increment, no shift
    lcdCmd(0x01);   // clear display
    ThisThread::sleep_for(2ms);
}

void lcdClear() {
    lcdCmd(0x01);
    ThisThread::sleep_for(2ms);
}

// col 0-15, row 0-1 (16×2 LCD)
void lcdSetCursor(int col, int row) {
    uint8_t addr = (row == 0) ? (0x80 + col) : (0xC0 + col);
    lcdCmd(addr);
}

// Print string at (col, row), pad to 16 chars
void lcdPrint(int col, int row, const char* text) {
    lcdSetCursor(col, row);
    int len = (int)strlen(text);
    for (int i = 0; i < 16; i++) {
        lcdChar(i < len ? text[i] : ' ');
    }
}

// Build a float string into a caller-supplied buffer (max 10 chars)
void floatToStr(float val, int decimals, char* out) {
    if (val < 0.0f) { *out++ = '-'; val = -val; }
    int whole = (int)val;
    if (decimals == 0) {
        sprintf(out, "%d", whole);
    } else {
        int dec = (int)((val - whole) * 10.0f);
        sprintf(out, "%d.%d", whole, dec);
    }
}

void printFloat(float val, int decimals = 1) {
    if (val < 0.0f) { uart.write("-", 1); val = -val; }
    int whole = (int)val;
    int len;
    if (decimals == 0) {
        len = sprintf(printBuf, "%d", whole);
    } else {
        int dec = (int)((val - whole) * 10.0f);
        len = sprintf(printBuf, "%d.%d", whole, dec);
    }
    uart.write(printBuf, len);
}

// =============================================================================
// Keypad
// =============================================================================
const char keyMap[16] = {
    '1','2','3','A',
    '4','5','6','B',
    '7','8','9','C',
    '*','0','#','D'
};

char scanKeypad() {
    for (int r = 0; r < 4; r++) {
        kRows = (~(1 << r)) & 0xF;
        ThisThread::sleep_for(1ms);
        for (int c = 0; c < 4; c++) {
            if (((kCols >> c) & 1) == 0) {
                while (((kCols >> c) & 1) == 0);   // wait for release
                kRows = 0xF;
                return keyMap[r * 4 + c];
            }
        }
    }
    kRows = 0xF;
    return '\0';
}

// =============================================================================
// Sensors
// =============================================================================
void readSensors() {
    currentTemp = lm35.read() * LM35_SCALE;
    currentGas  = gasSensor.read();              // 0.0–1.0 fraction
}

// =============================================================================
// Alarm logic
// =============================================================================
void checkAlarms() {
    bool tempOver = (currentTemp > TEMP_LIMIT_C);
    bool gasOver  = (currentGas  > GAS_LIMIT_FRAC);

    if (!alarmActive && (tempOver || gasOver)) {
        alarmActive = true;
        buzzer.output();
        buzzer = LOW;   // open-drain active LOW

        // Build compact LCD warning
        char row0[17], row1[17];
        if (tempOver && gasOver) {
            strcpy(row0, "!TEMP+GAS ALARM!");
        } else if (tempOver) {
            strcpy(row0, "! TEMP ALARM !  ");
        } else {
            strcpy(row0, "! GAS  ALARM !  ");
        }
        strcpy(row1, "Enter 5-dig code");
        lcdPrint(0, 0, row0);
        lcdPrint(0, 1, row1);

        uart.write("\r\n*** ALARM TRIGGERED ***\r\n", 26);
    }
}

// =============================================================================
// Ticker ISR — set flag
// =============================================================================
void on1Min() {
    flag1min = true;
}

// =============================================================================
// Main
// =============================================================================
int main() {
    // --- Hardware init ---
    buzzer.mode(OpenDrain);
    buzzer.input();   // buzzer OFF initially

    kCols.mode(PullUp);

    i2c.frequency(100000);

    lcdInit();
    lcdPrint(0, 0, "Afolarin Aina");
    lcdPrint(0, 1, "Smart home");

    uart.write("System started\r\n", 16);

    minuteTicker.attach(&on1Min, 60s);

    while (true) {

        // 1. Read sensors every loop
        readSensors();
        checkAlarms();

        // 2. Keypad
        char key = scanKeypad();

        if (key != '\0') {

            // --- Key 4: show gas state ---
            if (key == '4') {
                char gStr[10];
                floatToStr(currentGas * 100.0f, 1, gStr);   // show as % 0-100
                char row1[17];
                sprintf(row1, "Gas: %s%%     ", gStr);
                lcdPrint(0, 0, (currentGas > GAS_LIMIT_FRAC) ? "GAS: OVER LIMIT" : "GAS: NORMAL    ");
                lcdPrint(0, 1, row1);

                uart.write("Gas reading: ", 13);
                printFloat(currentGas * 100.0f);
                uart.write("%\r\n", 3);
            }

            // --- Key 5: show temp state ---
            else if (key == '5') {
                char tStr[10];
                floatToStr(currentTemp, 1, tStr);
                char row1[17];
                sprintf(row1, "Temp: %s C  ", tStr);
                lcdPrint(0, 0, (currentTemp > TEMP_LIMIT_C) ? "TEMP: OVER LIM " : "TEMP: NORMAL   ");
                lcdPrint(0, 1, row1);

                uart.write("Temp reading: ", 14);
                printFloat(currentTemp);
                uart.write("C\r\n", 3);
            }

            // --- Other keys: deactivation code entry ---
            else {
                if (codeIndex < CODE_LENGTH) {
                    codeBuffer[codeIndex++] = key;
                    codeBuffer[codeIndex]   = '\0';
                }
                uart.write("*", 1);   // 

                // Show asterisks on LCD row 1 as digits entered
                char stars[17] = "                ";
                for (int i = 0; i < codeIndex; i++) stars[i] = '*';
                stars[codeIndex] = '\0';
                lcdPrint(0, 1, stars);

                if (codeIndex >= CODE_LENGTH) {
                    if (strcmp(codeBuffer, DEACTIVATION_CODE) == 0) {
                        // Correct code
                        alarmActive = false;
                        buzzer.input();   // buzzer OFF

                        lcdPrint(0, 0, "Alarm Disabled!");
                        lcdPrint(0, 1, "                ");
                        ThisThread::sleep_for(2000ms);
                        lcdPrint(0, 0, "Smart Home");
                        lcdPrint(0, 1, "System Normal");

                        uart.write("\r\nAlarm Deactivated\r\n", 20);
                    } else {
                        // Wrong code
                        lcdPrint(0, 0, "Wrong Code!     ");
                        lcdPrint(0, 1, "Try again...    ");
                        ThisThread::sleep_for(1000ms);

                        if (alarmActive) {
                            lcdPrint(0, 0, "!!! ALARM ON !!!");
                            lcdPrint(0, 1, "Enter 5-dig code");
                        } else {
                            lcdPrint(0, 0, "Smart Home");
                            lcdPrint(0, 1, "System Normal");
                        }
                        uart.write("\r\nWrong Code\r\n", 13);
                    }

                    // Reset code buffer regardless
                    codeIndex = 0;
                    memset(codeBuffer, 0, sizeof(codeBuffer));
                }
            }
        }

        // 3. 1-minute status report
        if (flag1min) {
            flag1min = false;
            lcdPrint(0, 0, "-- System Tick --");
            lcdPrint(0, 1, alarmActive ? "STATE: ALARM ON" : "STATE: NORMAL  ");
            ThisThread::sleep_for(2000ms);

            if (alarmActive) {
                lcdPrint(0, 0, "!!! ALARM ON !!!");
                lcdPrint(0, 1, "Enter 5-dig code");
            } else {
                lcdPrint(0, 0, "Smart Home!");
                lcdPrint(0, 1, "System Normal");
            }

            uart.write("1-min report | ", 15);
            uart.write(alarmActive ? "ALARM ON" : "NORMAL  ", 8);
            uart.write(" | T:", 5); printFloat(currentTemp);
            uart.write("C | G:", 6); printFloat(currentGas * 100.0f);
            uart.write("%\r\n", 3);
        }

        // 4. UART status line (500 ms refresh)
        if (!alarmActive) {
            uart.write("NORMAL | T:", 11);
            printFloat(currentTemp);
            uart.write("C | G:", 6);
            printFloat(currentGas * 100.0f);
            uart.write("%\r\n", 3);
        } else {
            uart.write("ALARM  | T:", 11);
            printFloat(currentTemp);
            uart.write("C | G:", 6);
            printFloat(currentGas * 100.0f);
            uart.write("%\r\n", 3);
        }

        ThisThread::sleep_for(500ms);
    }
}