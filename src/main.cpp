#include <Wire.h>
#include <EEPROM.h>
#include <RTClib.h>
#include <TM1637Display.h>
#include "datetime.h"

#define CLK_PIN 3
#define DIO_PIN 4

// EEPROM Address Map (simplified, no DST tables)
#define ADDR_BRIGHTNESS        0x00  // 1 byte, 0-7
#define ADDR_FORMAT_12H        0x01  // 1 byte, 0=24h, 1=12h
#define ADDR_TZ_ID             0x02  // 1 byte, timezone ID (0-20)
#define ADDR_DST_RULES_VERSION 0x03  // 1 byte, version of DST rules
// Scheduled Brightness Dimming
#define ADDR_SCHEDULE_ENABLED  0x04  // 1 byte, 0=off, 1=on
#define ADDR_DIM_HOUR          0x05  // 1 byte, 0-23
#define ADDR_DIM_MINUTE        0x06  // 1 byte, 0-59
#define ADDR_BRIGHT_HOUR       0x07  // 1 byte, 0-23
#define ADDR_BRIGHT_MINUTE     0x08  // 1 byte, 0-59
#define ADDR_DIM_BRIGHTNESS    0x09  // 1 byte, 0-7 (brightness during dim period)
#define ADDR_BRIGHT_BRIGHTNESS 0x0A  // 1 byte, 0-7 (brightness during bright period)

// DST Rules Version for firmware compatibility checks
#define DST_RULES_VERSION 2

#define DS3231_I2C_ADDRESS 0x68
#define DS3231_STATUS_REGISTER 0x0F
#define DS3231_OSF_BIT 0x80

TM1637Display display(CLK_PIN, DIO_PIN);
RTC_DS3231 rtc;

// Timezone definitions with DST rules encoded in ID
struct Timezone {
  uint8_t id;
  int8_t utc_offset_hours;
  const char* name;
  uint8_t dst_rule;  // 0=None, 1=USA/Canada, 2=UK/EU
};

// DST Rule Type Definitions
#define DST_RULE_NONE              0
#define DST_RULE_USA_CANADA        1
#define DST_RULE_UK_EU             2
#define DST_RULE_AUSTRALIA         3
#define DST_RULE_NEW_ZEALAND       4
#define DST_RULE_BRAZIL            5

const Timezone timezones[] = {
  {0,   0, "UTC",                 DST_RULE_NONE},
  {1,  -5, "USA Eastern",         DST_RULE_USA_CANADA},
  {2,  -6, "USA Central",         DST_RULE_USA_CANADA},
  {3,  -7, "USA Mountain",        DST_RULE_USA_CANADA},
  {4,  -8, "USA Pacific",         DST_RULE_USA_CANADA},
  {5,  -3, "Canada Atlantic",     DST_RULE_USA_CANADA},
  {6,  -5, "Canada Eastern",      DST_RULE_USA_CANADA},
  {7,  -6, "Canada Central",      DST_RULE_USA_CANADA},
  {8,  -7, "Canada Mountain",     DST_RULE_NONE},
  {9,  -8, "Canada Pacific",      DST_RULE_USA_CANADA},
  {10,  0, "UK London",           DST_RULE_UK_EU},
  {11, -7, "Arizona",             DST_RULE_NONE},
  {12,-10, "Hawaii",              DST_RULE_NONE},
  {13, -9, "Samoa",               DST_RULE_NONE},
  {14,  1, "EU Central",          DST_RULE_UK_EU},
  {15,  2, "EU Eastern",          DST_RULE_UK_EU},
  {16, 10, "Australia Sydney",    DST_RULE_AUSTRALIA},
  {17,  9, "Australia Adelaide",  DST_RULE_AUSTRALIA},
  {18,  8, "Australia Perth",     DST_RULE_NONE},
  {19, 12, "New Zealand",         DST_RULE_NEW_ZEALAND},
  {20, -3, "Brazil Sao Paulo",    DST_RULE_BRAZIL}
};
const uint8_t NUM_TIMEZONES = sizeof(timezones) / sizeof(timezones[0]);

// Runtime state
bool dstActive = false;
uint8_t tzId = 0; // Default UTC
bool rtcDateValid = true;
bool rtcDatePendingSync = false;
// (DateTime functions are now in datetime.h / datetime.cpp)

bool clearRtcLostPower() {
  Wire.beginTransmission(DS3231_I2C_ADDRESS);
  Wire.write(DS3231_STATUS_REGISTER);
  if (Wire.endTransmission(false) != 0 ||
      Wire.requestFrom((uint8_t)DS3231_I2C_ADDRESS, (uint8_t)1) != 1) {
    return false;
  }

  uint8_t status = Wire.read();
  Wire.beginTransmission(DS3231_I2C_ADDRESS);
  Wire.write(DS3231_STATUS_REGISTER);
  Wire.write(status & (uint8_t)~DS3231_OSF_BIT);
  return Wire.endTransmission() == 0;
}

// Helper: Get timezone UTC offset in hours
int8_t getTimezoneOffset(uint8_t id) {
  for (uint8_t i = 0; i < NUM_TIMEZONES; i++) {
    if (timezones[i].id == id) return timezones[i].utc_offset_hours;
  }
  return 0;  // Default UTC
}

// Scheduled Brightness State
bool scheduleEnabled = false;
uint8_t dimHour = 22;
uint8_t dimMinute = 0;
uint8_t brightHour = 7;
uint8_t brightMinute = 0;
uint8_t dimBrightness = 1;
uint8_t brightBrightness = 5;
bool currentlyDim = false;

// Main DST check: dispatches to the appropriate algorithm based on timezone ID
void checkAndApplyDST() {
  if (!rtcDateValid) {
    dstActive = false;
    return;
  }

  DateTime now = rtc.now();
  int8_t localOffset = getTimezoneOffset(tzId);
  if (dstActive) localOffset += 1;
  DateTime localNow = now + TimeSpan((int32_t)localOffset * 3600L);
  
  // Get the DST rule type for the current timezone
  uint8_t dstRule = DST_RULE_NONE;
  for (uint8_t i = 0; i < NUM_TIMEZONES; i++) {
    if (timezones[i].id == tzId) {
      dstRule = timezones[i].dst_rule;
      break;
    }
  }
  
  // Apply the appropriate DST algorithm
  switch (dstRule) {
    case DST_RULE_USA_CANADA:
      dstActive = isDSTActive_USA_Canada(localNow.year(), localNow.month(), localNow.day());
      break;
    case DST_RULE_UK_EU:
      dstActive = isDSTActive_UK(localNow.year(), localNow.month(), localNow.day());
      break;
    case DST_RULE_AUSTRALIA:
      dstActive = isDSTActive_Australia(localNow.year(), localNow.month(), localNow.day());
      break;
    case DST_RULE_NEW_ZEALAND:
      dstActive = isDSTActive_NewZealand(localNow.year(), localNow.month(), localNow.day());
      break;
    case DST_RULE_BRAZIL:
      dstActive = isDSTActive_Brazil(localNow.year(), localNow.month(), localNow.day());
      break;
    default:
      dstActive = false;
      break;
  }
}

void updateDisplay() {
  if (!rtcDateValid) {
    const uint8_t invalidTime[4] = {0x40, 0xC0, 0x40, 0x40};
    display.setSegments(invalidTime, 4, 0);
    return;
  }

  DateTime now = rtc.now();  // RTC stores UTC
  
  // Calculate local time from UTC + timezone offset + DST
  int8_t offset = getTimezoneOffset(tzId);
  if (dstActive) offset += 1;
  int16_t localHour = (int16_t)now.hour() + offset;
  
  // Handle day wrap-around
  if (localHour < 0) localHour += 24;
  if (localHour >= 24) localHour -= 24;
  
  uint8_t h = (uint8_t)localHour;
  uint8_t m = now.minute();
  
  uint8_t format = EEPROM.read(ADDR_FORMAT_12H);
  
  // 7-segment encoding (0-9)
  const uint8_t digitToSegment[] = {
    0x3F, // 0
    0x06, // 1
    0x5B, // 2
    0x4F, // 3
    0x66, // 4
    0x6D, // 5
    0x7D, // 6
    0x07, // 7
    0x7F, // 8
    0x6F  // 9
  };
  
  if (format == 1) {
    // 12-hour format
    h = format12Hour(h);
  }
  
  // Split time into digits
  uint8_t digit0 = h / 10;
  uint8_t digit1 = h % 10;
  uint8_t digit2 = m / 10;
  uint8_t digit3 = m % 10;
  
  // Build segment array
  uint8_t segments[4];
  segments[0] = (digit0 == 0 && format == 1) ? 0x00 : digitToSegment[digit0];  // Hide leading zero in 12h
  segments[1] = digitToSegment[digit1] | 0x80;  // Always show colon (bit 7 of digit 1)
  segments[2] = digitToSegment[digit2];
  segments[3] = digitToSegment[digit3];
  
  // Display all segments
  display.setSegments(segments, 4, 0);
}



// Check if current time is within dim period (handles midnight wrap-around)
bool isInDimPeriod(uint8_t currentHour, uint8_t currentMinute) {
  uint16_t currentMinutes = currentHour * 60 + currentMinute;
  uint16_t dimMinutes = dimHour * 60 + dimMinute;
  uint16_t brightMinutes = brightHour * 60 + brightMinute;
  
  if (dimMinutes < brightMinutes) {
    // Normal case: dim period doesn't cross midnight (e.g., 22:00-07:00 next day)
    // Current time is in dim period if it's >= dim OR < bright
    return currentMinutes >= dimMinutes || currentMinutes < brightMinutes;
  } else {
    // Dim period is during the day (e.g., 08:00-18:00)
    return currentMinutes >= dimMinutes && currentMinutes < brightMinutes;
  }
}

// Check schedule and apply brightness if needed
void checkScheduledBrightness() {
  if (!scheduleEnabled || !rtcDateValid) {
    return;
  }
  
  // RTC stores UTC, calculate local time for schedule comparison
  DateTime now = rtc.now();
  int8_t offset = getTimezoneOffset(tzId);
  if (dstActive) offset += 1;
  int16_t localHour = (int16_t)now.hour() + offset;
  if (localHour < 0) localHour += 24;
  if (localHour >= 24) localHour -= 24;
  
  bool shouldBeDim = isInDimPeriod((uint8_t)localHour, now.minute());
  
  // Only update if state changed (to avoid unnecessary writes)
  if (shouldBeDim != currentlyDim) {
    currentlyDim = shouldBeDim;
    uint8_t newBrightness = shouldBeDim ? dimBrightness : brightBrightness;
    display.setBrightness(newBrightness);
    updateDisplay();
  }
}

void handleSerial() {
  // Read full line into buffer
  static char buf[64];
  static uint8_t pos = 0;

  while (Serial.available()) {
    char c = Serial.read();
    
    // Check for line termination
    if (c == '\n' || c == '\r') {
      if (pos == 0) continue;  // skip empty lines
      buf[pos] = '\0';
      pos = 0;

      Serial.print("DBG:RX ");
      Serial.println(buf);

      // Parse command from buffer
      if (buf[0] == 'T') {
        // T<hour>,<minute>,<second> - Browser sends LOCAL time, we store UTC in RTC
        int h, m, s;
        if (sscanf(buf + 1, "%d,%d,%d", &h, &m, &s) == 3 &&
            h >= 0 && h <= 23 && m >= 0 && m <= 59 && s >= 0 && s <= 59) {
          if (!rtcDateValid && !rtcDatePendingSync) {
            Serial.println("ERR:T date sync required");
            return;
          }

          // Convert local time to UTC
          int8_t offset = getTimezoneOffset(tzId);
          if (dstActive) offset += 1;
          int16_t utcHour = h - offset;
          
          int8_t dayDelta = 0;
          while (utcHour < 0) {
            utcHour += 24;
            dayDelta--;
          }
          while (utcHour >= 24) {
            utcHour -= 24;
            dayDelta++;
          }

          DateTime now = rtc.now();
          DateTime adjustedDate = now + TimeSpan((int32_t)dayDelta * 86400L);
          rtc.adjust(DateTime(adjustedDate.year(), adjustedDate.month(), adjustedDate.day(), (uint8_t)utcHour, m, s));

          if (!rtcDateValid && rtcDatePendingSync && clearRtcLostPower()) {
            rtcDateValid = true;
            rtcDatePendingSync = false;
          }

          checkAndApplyDST();
          updateDisplay();
          if (rtcDateValid) {
            Serial.print("OK:T");
            Serial.print(h); Serial.print(":");
            Serial.print(m); Serial.print(":");
            Serial.println(s);
          } else {
            Serial.println("ERR:T date sync and RTC status reset required");
          }
        } else {
          Serial.println("ERR:T expected h,m,s");
        }
      }
      else if (buf[0] == 'D') {
        // D<month>,<day>,<year> - Update date and recalculate DST
        int m, d, y;
        if (sscanf(buf + 1, "%d,%d,%d", &m, &d, &y) == 3 &&
            m >= 1 && m <= 12 && d >= 1 && d <= 31 && y >= 2026 && y <= 2035) {
          DateTime now = rtc.now();
          rtc.adjust(DateTime(y, m, d, now.hour(), now.minute(), now.second()));
          if (!rtcDateValid) rtcDatePendingSync = true;
          checkAndApplyDST();  // Recalculate DST status with new date
          updateDisplay();
          Serial.print("OK:D");
          Serial.print(m); Serial.print("/");
          Serial.print(d); Serial.print("/");
          Serial.println(y);
        } else {
          Serial.println("ERR:D expected m,d,y");
        }
      }
      else if (buf[0] == 'Q' && buf[1] == 'F' && buf[2] == '\0') {
        uint8_t stored = EEPROM.read(ADDR_FORMAT_12H);
        if (stored > 1) stored = 0;
        Serial.print("OK:QF");
        Serial.println(stored);
      }
      else if (buf[0] == 'F') {
        // F<0|1> (0=24h, 1=12h)
        int f;
        if (sscanf(buf + 1, "%d", &f) == 1 && (f == 0 || f == 1)) {
          EEPROM.update(ADDR_FORMAT_12H, f);
          updateDisplay();
          uint8_t stored = EEPROM.read(ADDR_FORMAT_12H);
          DateTime now = rtc.now();
          // Calculate local time for debug output
          int8_t offset = getTimezoneOffset(tzId);
          if (dstActive) offset += 1;
          int16_t localHour = (int16_t)now.hour() + offset;
          if (localHour < 0) localHour += 24;
          if (localHour >= 24) localHour -= 24;
          uint8_t shownHour = (stored == 1) ? format12Hour((uint8_t)localHour) : (uint8_t)localHour;
          Serial.print("DBG:F requested=");
          Serial.print(f);
          Serial.print(" stored=");
          Serial.print(stored);
          Serial.print(" rtcHour24UTC=");
          Serial.print(now.hour());
          Serial.print(" localHour=");
          Serial.print(localHour);
          Serial.print(" shownHour=");
          Serial.println(shownHour);
          Serial.print("OK:F");
          Serial.println(stored);
        } else {
          Serial.println("ERR:F expected 0 or 1");
        }
      }
      else if (buf[0] == 'Z') {
        // Z<tz_id> (0-20)
        // Timezone ID selector with DST rule dispatch
        int z = atoi(buf + 1);
        if (z >= 0 && z < NUM_TIMEZONES) {
          EEPROM.update(ADDR_TZ_ID, z);
          tzId = z;
          
          // Mark DST rules version
          EEPROM.update(ADDR_DST_RULES_VERSION, DST_RULES_VERSION);
          
          checkAndApplyDST();
          
          // Find the timezone name and DST rule
          const char* tzName = "Unknown";
          uint8_t dstRule = DST_RULE_NONE;
          for (uint8_t i = 0; i < NUM_TIMEZONES; i++) {
            if (timezones[i].id == z) {
              tzName = timezones[i].name;
              dstRule = timezones[i].dst_rule;
              break;
            }
          }
          
          Serial.print("OK:Z");
          Serial.println(z);
          Serial.print("DBG:TZ ");
          Serial.print(tzName);
          Serial.print(" rule=");
          Serial.println(dstRule);
        } else {
          Serial.print("ERR:Z expected 0..");
          Serial.println(NUM_TIMEZONES - 1);
        }
      }
      else if (buf[0] == 'B') {
        // B<0-7> (brightness)
        int b = atoi(buf + 1);
        if (b >= 0 && b <= 7) {
          EEPROM.update(ADDR_BRIGHTNESS, b);
          display.setBrightness(b);
          updateDisplay();
          Serial.print("OK:B");
          Serial.println(b);
        } else {
          Serial.println("ERR:B expected 0..7");
        }
      }
      else if (buf[0] == 'S' && buf[1] != '\0' && buf[2] == '\0') {
        // S<0|1> - Enable (1) or disable (0) scheduled dimming
        int s = atoi(buf + 1);
        if (s == 0 || s == 1) {
          scheduleEnabled = (s == 1);
          EEPROM.update(ADDR_SCHEDULE_ENABLED, s);
          Serial.print("OK:S");
          Serial.println(s);
        } else {
          Serial.println("ERR:S expected 0 or 1");
        }
      }
      else if (buf[0] == 'N') {
        // N<h>,<m>,<b> - Set night (dim) time and brightness
        int h, m, b;
        if (sscanf(buf + 1, "%d,%d,%d", &h, &m, &b) == 3 &&
            h >= 0 && h <= 23 && m >= 0 && m <= 59 && b >= 0 && b <= 7) {
          dimHour = h;
          dimMinute = m;
          dimBrightness = b;
          EEPROM.update(ADDR_DIM_HOUR, h);
          EEPROM.update(ADDR_DIM_MINUTE, m);
          EEPROM.update(ADDR_DIM_BRIGHTNESS, b);
          currentlyDim = false;  // Force re-check on next cycle
          Serial.print("OK:N");
          Serial.print(h); Serial.print(":");
          Serial.print(m); Serial.print(":");
          Serial.println(b);
        } else {
          Serial.println("ERR:N expected h,m,b");
        }
      }
      else if (buf[0] == 'Y') {
        // Y<h>,<m>,<b> - Set day (bright) time and brightness
        int h, m, b;
        if (sscanf(buf + 1, "%d,%d,%d", &h, &m, &b) == 3 &&
            h >= 0 && h <= 23 && m >= 0 && m <= 59 && b >= 0 && b <= 7) {
          brightHour = h;
          brightMinute = m;
          brightBrightness = b;
          EEPROM.update(ADDR_BRIGHT_HOUR, h);
          EEPROM.update(ADDR_BRIGHT_MINUTE, m);
          EEPROM.update(ADDR_BRIGHT_BRIGHTNESS, b);
          currentlyDim = false;  // Force re-check on next cycle
          Serial.print("OK:Y");
          Serial.print(h); Serial.print(":");
          Serial.print(m); Serial.print(":");
          Serial.println(b);
        } else {
          Serial.println("ERR:Y expected h,m,b");
        }
      }
      else if (buf[0] == 'Q' && buf[1] == 'S' && buf[2] == '\0') {
        // QS - Query schedule settings
        Serial.print("OK:QS enabled=");
        Serial.print(scheduleEnabled ? 1 : 0);
        Serial.print(",dim=");
        if (dimHour < 10) Serial.print("0");
        Serial.print(dimHour);
        Serial.print(":");
        if (dimMinute < 10) Serial.print("0");
        Serial.print(dimMinute);
        Serial.print(":");
        Serial.print(dimBrightness);
        Serial.print(",bright=");
        if (brightHour < 10) Serial.print("0");
        Serial.print(brightHour);
        Serial.print(":");
        if (brightMinute < 10) Serial.print("0");
        Serial.print(brightMinute);
        Serial.print(":");
        Serial.println(brightBrightness);
      }
      else {
        Serial.print("ERR:UNKNOWN ");
        Serial.println(buf);
      }

      return;
    }
    else if (pos < sizeof(buf) - 1) {
      buf[pos++] = c;
    } else {
      pos = 0;
      Serial.println("ERR:RX overflow");
    }
  }
}


void setup() {
  Serial.begin(9600);
  Wire.begin();
  rtc.begin();

  rtcDateValid = !rtc.lostPower();
  
  Serial.println("DBG:Boot");
  if (!rtcDateValid) {
    Serial.println("DBG:RTC_LOST_POWER");
  }
  Serial.print("DBG:DST_RULES_VERSION=");
  Serial.println(DST_RULES_VERSION);

  // Load settings from EEPROM
  uint8_t brightness = EEPROM.read(ADDR_BRIGHTNESS);
  if (brightness > 7) brightness = 5;
  display.setBrightness(brightness);
  
  // Load timezone ID
  uint8_t tzByte = EEPROM.read(ADDR_TZ_ID);
  if (tzByte >= NUM_TIMEZONES) {
    tzId = 0;  // Default UTC
  } else {
    tzId = tzByte;
  }
  
  // Check DST rules version compatibility
  uint8_t storedVersion = EEPROM.read(ADDR_DST_RULES_VERSION);
  if (storedVersion != DST_RULES_VERSION && storedVersion != 0) {
    Serial.print("DBG:RULE_VERSION_MISMATCH stored=");
    Serial.print(storedVersion);
    Serial.print(" current=");
    Serial.println(DST_RULES_VERSION);
  }
  
  // Check initial DST status
  checkAndApplyDST();
  
  Serial.print("DBG:Timezone=");
  for (uint8_t i = 0; i < NUM_TIMEZONES; i++) {
    if (timezones[i].id == tzId) {
      Serial.println(timezones[i].name);
      break;
    }
  }

  // Load scheduled brightness settings from EEPROM
  uint8_t schedByte = EEPROM.read(ADDR_SCHEDULE_ENABLED);
  scheduleEnabled = (schedByte == 1);
  
  uint8_t dh = EEPROM.read(ADDR_DIM_HOUR);
  uint8_t dm = EEPROM.read(ADDR_DIM_MINUTE);
  uint8_t bh = EEPROM.read(ADDR_BRIGHT_HOUR);
  uint8_t bm = EEPROM.read(ADDR_BRIGHT_MINUTE);
  uint8_t db = EEPROM.read(ADDR_DIM_BRIGHTNESS);
  uint8_t bb = EEPROM.read(ADDR_BRIGHT_BRIGHTNESS);
  
  // Validate and use defaults if corrupted
  dimHour = (dh <= 23) ? dh : 22;
  dimMinute = (dm <= 59) ? dm : 0;
  brightHour = (bh <= 23) ? bh : 7;
  brightMinute = (bm <= 59) ? bm : 0;
  dimBrightness = (db <= 7) ? db : 1;
  brightBrightness = (bb <= 7) ? bb : 5;
  
  Serial.print("DBG:Schedule enabled=");
  Serial.println(scheduleEnabled);

  updateDisplay();
}

void loop() {
  handleSerial();
  checkAndApplyDST();
  
  // Check and apply scheduled brightness
  checkScheduledBrightness();
  
  updateDisplay();
  delay(500);
}
