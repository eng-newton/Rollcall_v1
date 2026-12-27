
#include <WiFi.h>
#include <HTTPClient.h>
#include <SPI.h>
#include <SD.h>
#include <MFRC522.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <ThreeWire.h>
#include <RtcDS1302.h>
#include <ArduinoJson.h>
#include <time.h>

#include "config.h"

// ==========================================
// HARDWARE OBJECTS
// ==========================================

MFRC522 rfid(RFID_SS, RFID_RST);

LiquidCrystal_I2C lcd(
  LCD_ADDRESS,
  LCD_COLUMNS,
  LCD_ROWS
);

ThreeWire rtcWire(RTC_IO, RTC_SCLK, RTC_CE);
RtcDS1302<ThreeWire> rtc(rtcWire);

// ==========================================
// GLOBAL STATE
// ==========================================

bool sdReady = false;
bool wifiConnected = false;
bool uploading = false;
bool writingData = false;
bool showingMessage = false;

unsigned long lastWifiAttempt = 0;
unsigned long lastSync = 0;
unsigned long lastLCD = 0;
unsigned long lastRTCUpdate = 0;
unsigned long messageUntil = 0;

unsigned long lastLedUpdate = 0;
unsigned long lastMenuPress = 0;
unsigned long lastOkPress = 0;

String lastUID = "";
String displayLine1 = "";
String displayLine2 = "";

unsigned long lastCardTime = 0;

int displayPage = 0;

// ==========================================
// LED MANAGER
// ==========================================

void updateLEDs() {

  unsigned long now = millis();

  // Red: SD write pulse, or continuous fault indication
  if (writingData) {
    digitalWrite(LED_RED, HIGH);
  } else if (!sdReady) {
    digitalWrite(LED_RED, (now / 300) % 2);
  } else {
    digitalWrite(LED_RED, LOW);
  }

  // Yellow: network and synchronization activity
  if (uploading) {
    // Two quick flashes during upload
    unsigned long phase = now % 1000;
    digitalWrite(
      LED_YELLOW,
      (phase < 120 || (phase >= 240 && phase < 360))
    );
  } else if (!wifiConnected) {
    // Slow blink when offline
    digitalWrite(LED_YELLOW, (now / 700) % 2);
  } else {
    digitalWrite(LED_YELLOW, LOW);
  }

  // Green: connected and idle
  digitalWrite(
    LED_GREEN,
    wifiConnected && !uploading && sdReady
  );
}

// ==========================================
// BUZZER MANAGER
// ==========================================

void beep(int duration = 100) {
  digitalWrite(BUZZER_PIN, HIGH);
  delay(duration);
  digitalWrite(BUZZER_PIN, LOW);
}

// ==========================================
// LCD MANAGER
// ==========================================

void showMessage(String line1, String line2,
                 unsigned long duration = 2500) {

  displayLine1 = line1;
  displayLine2 = line2;

  showingMessage = true;
  messageUntil = millis() + duration;

  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print(line1.substring(0, 16));

  lcd.setCursor(0, 1);
  lcd.print(line2.substring(0, 16));
}

void updateLCD() {

  if (millis() - lastLCD < LCD_REFRESH) return;

  lastLCD = millis();

  if (showingMessage) {
    if (millis() < messageUntil) return;
    showingMessage = false;
  }

  lcd.clear();

  if (displayPage == 0) {

    RtcDateTime now = rtc.GetDateTime();

    char timeBuffer[17];

    snprintf(
      timeBuffer,
      sizeof(timeBuffer),
      "%02u:%02u:%02u",
      now.Hour(),
      now.Minute(),
      now.Second()
    );

    lcd.setCursor(0, 0);
    lcd.print(timeBuffer);

    lcd.setCursor(0, 1);

    if (!sdReady) {
      lcd.print("SD CARD ERROR");
    } else if (!wifiConnected) {
      lcd.print("OFFLINE MODE");
    } else if (uploading) {
      lcd.print("UPLOADING...");
    } else {
      lcd.print("READY TO SCAN");
    }
  }

  else if (displayPage == 1) {

    lcd.setCursor(0, 0);
    lcd.print("ROLLCALL V1");

    lcd.setCursor(0, 1);

    lcd.print(
      wifiConnected ? "WiFi: ONLINE" : "WiFi: OFFLINE"
    );
  }

  else if (displayPage == 2) {

    lcd.setCursor(0, 0);
    lcd.print("SD STORAGE");

    lcd.setCursor(0, 1);
    lcd.print(sdReady ? "CARD READY" : "CARD ERROR");
  }
}

// ==========================================
// RTC MANAGER
// ==========================================

String getTimestamp() {

  RtcDateTime now = rtc.GetDateTime();

  char buffer[25];

  snprintf(
    buffer,
    sizeof(buffer),
    "%04u-%02u-%02u %02u:%02u:%02u",
    now.Year(),
    now.Month(),
    now.Day(),
    now.Hour(),
    now.Minute(),
    now.Second()
  );

  return String(buffer);
}

void initializeRTC() {

  rtc.Begin();

  rtc.SetIsWriteProtected(false);
  rtc.SetIsRunning(true);

  if (!rtc.IsDateTimeValid()) {

    // Initial fallback: firmware compilation time.
    rtc.SetDateTime(
      RtcDateTime(__DATE__, __TIME__)
    );

    Serial.println("RTC initialized using compile time");
  }

  Serial.println("RTC initialized");
}

// Update RTC from internet time when available.

void synchronizeRTC() {

  if (!wifiConnected) return;

  if (millis() - lastRTCUpdate < 3600000) return;

  configTime(
    3 * 3600,
    0,
    "pool.ntp.org",
    "time.google.com"
  );

  struct tm timeInfo;

  if (getLocalTime(&timeInfo, 1500)) {

    rtc.SetDateTime(
      RtcDateTime(
        timeInfo.tm_year + 1900,
        timeInfo.tm_mon + 1,
        timeInfo.tm_mday,
        timeInfo.tm_hour,
        timeInfo.tm_min,
        timeInfo.tm_sec
      )
    );

    lastRTCUpdate = millis();

    Serial.println("RTC synchronized with NTP");
  }
}

// ==========================================
// STORAGE MANAGER
// ==========================================

bool initializeStorage() {

  if (!SD.begin(SD_CS, SPI, 10000000)) {

    Serial.println("SD initialization failed");

    return false;
  }

  if (!SD.exists(PENDING_FILE)) {

    File file = SD.open(PENDING_FILE, FILE_WRITE);

    if (file) file.close();
  }

  Serial.println("SD card ready");

  return true;
}

String generateUUID() {

  uint32_t a = esp_random();
  uint32_t b = esp_random();
  uint32_t c = esp_random();
  uint32_t d = esp_random();

  char uuid[37];

  snprintf(
    uuid,
    sizeof(uuid),
    "%08lx-%04x-%04x-%04x-%08lx",
    (unsigned long)a,
    (unsigned int)(b >> 16),
    (unsigned int)(c & 0x0fff) | 0x4000,
    (unsigned int)(d >> 16) & 0x3fff | 0x8000,
    (unsigned long)d
  );

  return String(uuid);
}

bool saveAttendance(String uid) {

  if (!sdReady) return false;

  writingData = true;

  updateLEDs();

  StaticJsonDocument<256> doc;

  String uuid = generateUUID();

  doc["uuid"] = uuid;
  doc["device_id"] = DEVICE_ID;
  doc["card_uid"] = uid;
  doc["timestamp"] = getTimestamp();

  doc["status"] = "present";

  String json;

  serializeJson(doc, json);

  File file = SD.open(PENDING_FILE, FILE_APPEND);

  if (!file) {

    writingData = false;

    Serial.println("Could not open attendance file");

    return false;
  }

  size_t written = file.println(json);

  file.flush();
  file.close();

  writingData = false;

  updateLEDs();

  if (written == 0) return false;

  Serial.println("Attendance saved:");
  Serial.println(json);

  return true;
}

// ==========================================
// RFID MANAGER
// ==========================================

String readRFID() {

  if (!rfid.PICC_IsNewCardPresent()) {
    return "";
  }

  if (!rfid.PICC_ReadCardSerial()) {
    return "";
  }

  String uid = "";

  for (byte i = 0; i < rfid.uid.size; i++) {

    if (rfid.uid.uidByte[i] < 0x10) {
      uid += "0";
    }

    uid += String(
      rfid.uid.uidByte[i],
      HEX
    );
  }

  uid.toUpperCase();

  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();

  return uid;
}

void processRFID() {

  String uid = readRFID();

  if (uid.length() == 0) return;

  // Prevent repeated reads of the same card
  // during one continuous presentation.

  if (uid == lastUID &&
      millis() - lastCardTime < RFID_DEBOUNCE) {
    return;
  }

  lastUID = uid;
  lastCardTime = millis();

  Serial.println("RFID detected: " + uid);

  if (!sdReady) {

    showMessage("STORAGE ERROR", "Attendance NOT saved");

    beep(500);

    return;
  }

  if (saveAttendance(uid)) {

    beep(100);

    showMessage(
      "CARD RECORDED",
      uid,
      2500
    );

  } else {

    showMessage(
      "WRITE FAILED",
      "Please retry"
    );

    beep(500);
  }
}

// ==========================================
// NETWORK MANAGER
// ==========================================

void connectWiFi() {

  if (WiFi.status() == WL_CONNECTED) {

    wifiConnected = true;

    return;
  }

  wifiConnected = false;

  if (millis() - lastWifiAttempt < WIFI_RETRY_INTERVAL) {
    return;
  }

  lastWifiAttempt = millis();

  Serial.println("Connecting to WiFi...");

  WiFi.begin(
    WIFI_SSID,
    WIFI_PASSWORD
  );
}

void updateNetworkStatus() {

  wifiConnected =
    WiFi.status() == WL_CONNECTED;
}

// ==========================================
// SYNC MANAGER
// ==========================================

// Upload a batch of pending records.
// Server must return UUIDs it has durably accepted:
// {"acknowledged":["uuid-1","uuid-2"]}

bool syncPending() {

  if (!wifiConnected || !sdReady || uploading) {
    return false;
  }

  File source = SD.open(PENDING_FILE, FILE_READ);

  if (!source) return false;

  String lines[MAX_BATCH_SIZE];

  int count = 0;

  while (source.available() && count < MAX_BATCH_SIZE) {

    String line = source.readStringUntil('\n');

    line.trim();

    if (line.length() > 0) {
      lines[count++] = line;
    }
  }

  source.close();

  if (count == 0) return false;

  uploading = true;

  updateLEDs();

  String payload =
    "{\"device_id\":\"" DEVICE_ID "\",\"records\":[";

  for (int i = 0; i < count; i++) {

    if (i > 0) payload += ",";

    payload += lines[i];
  }

  payload += "]}";

  WiFiClient client;

  HTTPClient http;

  http.setTimeout(8000);

  if (!http.begin(client, API_URL)) {

    uploading = false;

    return false;
  }

  http.addHeader(
    "Content-Type",
    "application/json"
  );

  int responseCode = http.POST(payload);

  String response = "";

  if (responseCode == HTTP_CODE_OK ||
      responseCode == HTTP_CODE_CREATED) {

    response = http.getString();
  }

  http.end();

  bool success = false;

  if (responseCode >= 200 && responseCode < 300) {

    StaticJsonDocument<2048> responseDoc;

    DeserializationError error =
      deserializeJson(responseDoc, response);

    if (!error &&
        responseDoc["acknowledged"].is<JsonArray>()) {

      JsonArray acknowledged =
        responseDoc["acknowledged"].as<JsonArray>();

      if (acknowledged.size() > 0) {

        // Preserve unacknowledged records.
        success = true;

        if (!SD.remove(TEMP_FILE) &&
            SD.exists(TEMP_FILE)) {
          success = false;
        }

        File tempFile;

        if (success) {
          tempFile = SD.open(TEMP_FILE, FILE_WRITE);
          if (!tempFile) success = false;
        }

        if (success) {

          File original = SD.open(PENDING_FILE, FILE_READ);

          if (!original) {
            success = false;
          } else {

            while (original.available()) {

              String line =
                original.readStringUntil('\n');

              line.trim();

              if (line.length() == 0) continue;

              StaticJsonDocument<256> recordDoc;

              if (deserializeJson(recordDoc, line)) {
                // Do not discard malformed records.
                tempFile.println(line);
                continue;
              }

              String uuid =
                recordDoc["uuid"] | "";

              bool wasAcknowledged = false;

              for (JsonVariant item : acknowledged) {

                if (item.as<String>() == uuid) {
                  wasAcknowledged = true;
                  break;
                }
              }

              if (!wasAcknowledged) {
                tempFile.println(line);
              }
            }

            original.close();
          }

          tempFile.flush();
          tempFile.close();
        }

        if (success) {

          // Replace pending file with remaining records.
          if (SD.remove(PENDING_FILE)) {

            if (!SD.rename(TEMP_FILE, PENDING_FILE)) {
              success = false;
            }

          } else {
            success = false;
          }
        }
      }
    }
  }

  uploading = false;

  updateLEDs();

  if (success) {
    Serial.println("Batch synchronization acknowledged");
  } else {
    Serial.println("Synchronization incomplete; retry later");
  }

  return success;
}

// ==========================================
// BUTTON MANAGER
// ==========================================

void processButtons() {

  unsigned long now = millis();

  if (digitalRead(BUTTON_MENU) == LOW &&
      now - lastMenuPress > 300) {

    lastMenuPress = now;

    displayPage++;

    if (displayPage > 2) displayPage = 0;

    showingMessage = false;

    beep(50);
  }

  if (digitalRead(BUTTON_OK) == LOW &&
      now - lastOkPress > 300) {

    lastOkPress = now;

    if (displayPage == 0) {
      displayPage = 1;
    } else {
      displayPage = 0;
    }

    showingMessage = false;

    beep(50);
  }
}

// ==========================================
// SETUP
// ==========================================

void setup() {

  Serial.begin(115200);

  pinMode(LED_RED, OUTPUT);
  pinMode(LED_YELLOW, OUTPUT);
  pinMode(LED_GREEN, OUTPUT);

  pinMode(BUZZER_PIN, OUTPUT);

  pinMode(BUTTON_MENU, INPUT_PULLUP);

  // GPIO34 requires an external 10k pull-up.
  pinMode(BUTTON_OK, INPUT);

  digitalWrite(BUZZER_PIN, LOW);

  digitalWrite(LED_RED, LOW);
  digitalWrite(LED_YELLOW, LOW);
  digitalWrite(LED_GREEN, LOW);

  // LCD
  Wire.begin(21, 22);

  lcd.init();
  lcd.backlight();

  showMessage(
    "ROLLCALL V1",
    "Starting..."
  );

  // SPI shared between RFID and SD
  SPI.begin(18, 19, 23);

  // RTC
  initializeRTC();

  // SD
  sdReady = initializeStorage();

  // RFID
  rfid.PCD_Init();

  // WiFi
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  showMessage(
    "SYSTEM READY",
    sdReady ? "Offline capable" : "SD ERROR"
  );

  beep(100);

  Serial.println("Rollcall_v1 started");
}

// ==========================================
// MAIN LOOP
// ==========================================

void loop() {

  updateNetworkStatus();

  connectWiFi();

  updateLEDs();

  updateLCD();

  processButtons();

  processRFID();

  synchronizeRTC();

  // Synchronize pending records periodically.
  if (wifiConnected &&
      millis() - lastSync >= SYNC_INTERVAL) {

    lastSync = millis();

    syncPending();
  }
}
