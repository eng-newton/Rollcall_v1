#include <WiFi.h>
#include <WiFiClientSecure.h>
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

#ifndef BLOCKED_FILE
#define BLOCKED_FILE "/blocked.jsonl"
#endif
#ifndef ALLOWLIST_FILE
#define ALLOWLIST_FILE "/allowlist.csv"
#endif
#ifndef MAX_ALLOWLIST
#define MAX_ALLOWLIST 256
#endif

struct Member {
  String uid;
  String code;   // Admission or Staff No.
  String name;
  String role;   // STUDENT or TEACHER
  bool isIn;
};

MFRC522 rfid(RFID_SS, RFID_RST);
LiquidCrystal_I2C lcd(LCD_ADDRESS, LCD_COLUMNS, LCD_ROWS);
ThreeWire rtcWire(RTC_IO, RTC_SCLK, RTC_CE);
RtcDS1302<ThreeWire> rtc(rtcWire);

Member allowlist[MAX_ALLOWLIST];
int allowCount = 0;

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
unsigned long lastMenuPress = 0;
unsigned long lastOkPress = 0;
unsigned long lastCardTime = 0;

String lastUID = "";
int displayPage = 0;

void selectSPI(int activeCS) {
  digitalWrite(RFID_SS, HIGH);
  digitalWrite(SD_CS, HIGH);
  if (activeCS == RFID_SS || activeCS == SD_CS) {
    digitalWrite(activeCS, LOW);
  }
}

void beep(int duration = 100, int times = 1) {
  for (int i = 0; i < times; i++) {
    digitalWrite(BUZZER_PIN, HIGH);
    delay(duration);
    digitalWrite(BUZZER_PIN, LOW);
    if (i + 1 < times) delay(70);
  }
}

void updateLEDs() {
  unsigned long now = millis();
  if (writingData) digitalWrite(LED_RED, HIGH);
  else if (!sdReady) digitalWrite(LED_RED, (now / 300) % 2);
  else digitalWrite(LED_RED, LOW);

  if (uploading) {
    unsigned long phase = now % 1000;
    digitalWrite(LED_YELLOW, (phase < 120 || (phase >= 240 && phase < 360)));
  } else if (!wifiConnected) {
    digitalWrite(LED_YELLOW, (now / 700) % 2);
  } else {
    digitalWrite(LED_YELLOW, LOW);
  }

  digitalWrite(LED_GREEN, wifiConnected && !uploading && sdReady);
}

void showMessage(const String& line1, const String& line2, unsigned long duration = 2500) {
  showingMessage = true;
  messageUntil = millis() + duration;
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print(line1.substring(0, LCD_COLUMNS));
  lcd.setCursor(0, 1);
  lcd.print(line2.substring(0, LCD_COLUMNS));
}

String getTimestamp() {
  RtcDateTime now = rtc.GetDateTime();
  char buf[25];
  snprintf(buf, sizeof(buf), "%04u-%02u-%02u %02u:%02u:%02u",
           now.Year(), now.Month(), now.Day(), now.Hour(), now.Minute(), now.Second());
  return String(buf);
}

void loadAllowlist() {
  allowCount = 0;
  if (!sdReady) return;
  selectSPI(SD_CS);
  File f = SD.open(ALLOWLIST_FILE, FILE_READ);
  if (!f) {
    selectSPI(-1);
    return;
  }
  while (f.available() && allowCount < MAX_ALLOWLIST) {
    String line = f.readStringUntil('\n');
    line.trim();
    if (line.length() == 0 || line.startsWith("uid")) continue;
    int p1 = line.indexOf(','), p2 = line.indexOf(',', p1 + 1), p3 = line.indexOf(',', p2 + 1);
    if (p1 < 0 || p2 < 0 || p3 < 0) continue;
    Member m;
    m.uid = line.substring(0, p1); m.uid.trim(); m.uid.toUpperCase();
    m.code = line.substring(p1 + 1, p2); m.code.trim();
    m.name = line.substring(p2 + 1, p3); m.name.trim();
    m.role = line.substring(p3 + 1); m.role.trim();
    m.isIn = false;
    allowlist[allowCount++] = m;
  }
  f.close();
  selectSPI(-1);
  Serial.printf("Allowlist loaded: %d members\n", allowCount);
}

int findMember(const String& uid) {
  for (int i = 0; i < allowCount; i++) {
    if (allowlist[i].uid == uid) return i;
  }
  return -1;
}

String generateUUID() {
  uint32_t a = esp_random(), b = esp_random(), c = esp_random(), d = esp_random();
  char uuid[37];
  snprintf(uuid, sizeof(uuid), "%08lx-%04x-%04x-%04x-%08lx",
           (unsigned long)a, (unsigned int)(b >> 16),
           ((unsigned int)(c & 0x0fff)) | 0x4000,
           (((unsigned int)(d >> 16)) & 0x3fff) | 0x8000, (unsigned long)d);
  return String(uuid);
}

bool appendJsonLine(const char* path, const String& json) {
  if (!sdReady) return false;
  writingData = true;
  updateLEDs();
  selectSPI(SD_CS);
  File file = SD.open(path, FILE_APPEND);
  bool ok = false;
  if (file) {
    ok = file.println(json) > 0;
    file.flush();
    file.close();
  }
  selectSPI(-1);
  writingData = false;
  updateLEDs();
  return ok;
}

bool saveAttendance(int idx) {
  Member& m = allowlist[idx];
  m.isIn = !m.isIn;
  const char* dir = m.isIn ? "IN" : "OUT";

  JsonDocument doc;
  doc["uuid"] = generateUUID();
  doc["device_id"] = DEVICE_ID;
  doc["card_uid"] = m.uid;
  doc["member_code"] = m.code;
  doc["role"] = m.role;
  doc["direction"] = dir;
  doc["timestamp"] = getTimestamp();

  String json;
  serializeJson(doc, json);
  if (!appendJsonLine(PENDING_FILE, json)) {
    m.isIn = !m.isIn; // Revert toggle if write failed
    return false;
  }
  return true;
}

void logBlockedRFID(const String& uid) {
  JsonDocument doc;
  doc["uuid"] = generateUUID();
  doc["device_id"] = DEVICE_ID;
  doc["card_uid"] = uid;
  doc["reason"] = "UNREGISTERED_RFID";
  doc["timestamp"] = getTimestamp();
  String json;
  serializeJson(doc, json);
  appendJsonLine(BLOCKED_FILE, json);
}

String readRFID() {
  selectSPI(RFID_SS);
  if (!rfid.PICC_IsNewCardPresent() || !rfid.PICC_ReadCardSerial()) {
    selectSPI(-1);
    return "";
  }
  String uid;
  for (byte i = 0; i < rfid.uid.size; i++) {
    if (rfid.uid.uidByte[i] < 0x10) uid += "0";
    uid += String(rfid.uid.uidByte[i], HEX);
  }
  uid.toUpperCase();
  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();
  selectSPI(-1);
  return uid;
}

void processRFID() {
  String uid = readRFID();
  if (uid.length() == 0) return;

  if (uid == lastUID && millis() - lastCardTime < RFID_DEBOUNCE) return;
  lastUID = uid;
  lastCardTime = millis();

  if (!sdReady) {
    showMessage("STORAGE ERROR", "Not saved");
    beep(250, 2);
    return;
  }

  int idx = findMember(uid);
  if (idx < 0) {
    logBlockedRFID(uid);
    showMessage("DENIED: UNKNOWN", uid, 2500);
    beep(180, 3);
    return;
  }

  if (saveAttendance(idx)) {
    Member& m = allowlist[idx];
    beep(90, 1);
    showMessage(m.code + " " + (m.isIn ? "ARRIVED" : "LEFT"), m.name, 2500);
  } else {
    showMessage("WRITE FAILED", "Retry tap");
    beep(250, 2);
  }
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
    char buf[17];
    snprintf(buf, sizeof(buf), "%02u:%02u:%02u", now.Hour(), now.Minute(), now.Second());
    lcd.setCursor(0, 0); lcd.print(buf);
    lcd.setCursor(0, 1);
    lcd.print(!sdReady ? "SD CARD ERROR" : (!wifiConnected ? "OFFLINE MODE" : (uploading ? "UPLOADING..." : "READY TO SCAN")));
  } else if (displayPage == 1) {
    lcd.setCursor(0, 0); lcd.print("ROLLCALL V1");
    lcd.setCursor(0, 1); lcd.print(wifiConnected ? "WiFi: ONLINE" : "WiFi: OFFLINE");
  } else {
    lcd.setCursor(0, 0); lcd.print("ALLOWLIST");
    lcd.setCursor(0, 1); lcd.print(String(allowCount) + " REGISTERED");
  }
}

void initializeRTC() {
  rtc.Begin();
  rtc.SetIsWriteProtected(false);
  rtc.SetIsRunning(true);
  if (!rtc.IsDateTimeValid()) {
    rtc.SetDateTime(RtcDateTime(__DATE__, __TIME__));
  }
}

void synchronizeRTC() {
  if (!wifiConnected || millis() - lastRTCUpdate < 3600000) return;
  configTime(3 * 3600, 0, "pool.ntp.org", "time.google.com");
  struct tm ti;
  if (getLocalTime(&ti, 1500)) {
    rtc.SetDateTime(RtcDateTime(ti.tm_year + 1900, ti.tm_mon + 1, ti.tm_mday, ti.tm_hour, ti.tm_min, ti.tm_sec));
    lastRTCUpdate = millis();
  }
}

bool syncPending() {
  if (!wifiConnected || !sdReady || uploading) return false;

  selectSPI(SD_CS);
  File source = SD.open(PENDING_FILE, FILE_READ);
  if (!source) { selectSPI(-1); return false; }

  String lines[MAX_BATCH_SIZE];
  int count = 0;
  while (source.available() && count < MAX_BATCH_SIZE) {
    String line = source.readStringUntil('\n');
    line.trim();
    if (line.length() > 0) lines[count++] = line;
  }
  source.close();
  selectSPI(-1);
  if (count == 0) return false;

  uploading = true;
  updateLEDs();

  String payload = "{\"device_id\":\"" DEVICE_ID "\",\"records\":[";
  for (int i = 0; i < count; i++) {
    if (i > 0) payload += ",";
    payload += lines[i];
  }
  payload += "]}";

  WiFiClientSecure client;
  client.setInsecure(); // Swap to setCACert() in production
  HTTPClient http;
  http.setTimeout(8000);

  int code = -1;
  String response;
  if (http.begin(client, API_URL)) {
    http.addHeader("Content-Type", "application/json");
    code = http.POST(payload);
    if (code >= 200 && code < 300) response = http.getString();
    http.end();
  }

  bool compacted = false;
  if (code >= 200 && code < 300) {
    JsonDocument respDoc;
    if (!deserializeJson(respDoc, response) && respDoc["acknowledged"].is<JsonArray>()) {
      JsonArray ack = respDoc["acknowledged"].as<JsonArray>();
      if (ack.size() > 0) {
        selectSPI(SD_CS);
        SD.remove(TEMP_FILE);
        File temp = SD.open(TEMP_FILE, FILE_WRITE);
        File orig = SD.open(PENDING_FILE, FILE_READ);
        if (temp && orig) {
          while (orig.available()) {
            String line = orig.readStringUntil('\n');
            line.trim();
            if (!line.length()) continue;
            JsonDocument rec;
            String uuid;
            if (!deserializeJson(rec, line)) uuid = rec["uuid"] | "";
            bool found = false;
            for (JsonVariant v : ack) {
              if (v.as<String>() == uuid && uuid.length() > 0) { found = true; break; }
            }
            if (!found) temp.println(line);
          }
          temp.flush();
          temp.close();
          orig.close();

          // Backup before swap so power loss doesn't wipe un-renamed data
          SD.remove("/pending.bak");
          if (SD.rename(PENDING_FILE, "/pending.bak")) {
            if (SD.rename(TEMP_FILE, PENDING_FILE)) {
              SD.remove("/pending.bak");
              compacted = true;
            } else {
              SD.rename("/pending.bak", PENDING_FILE);
            }
          }
        }
        selectSPI(-1);
      }
    }
  }

  uploading = false;
  updateLEDs();
  return compacted;
}

void processButtons() {
  unsigned long now = millis();
  if (digitalRead(BUTTON_MENU) == LOW && now - lastMenuPress > 300) {
    lastMenuPress = now;
    displayPage = (displayPage + 1) % 3;
    showingMessage = false;
    beep(50, 1);
  }
  if (digitalRead(BUTTON_OK) == LOW && now - lastOkPress > 300) {
    lastOkPress = now;
    displayPage = (displayPage == 0) ? 1 : 0;
    showingMessage = false;
    beep(50, 1);
  }
}

void setup() {
  Serial.begin(115200);
  pinMode(RFID_SS, OUTPUT);
  pinMode(SD_CS, OUTPUT);
  pinMode(LED_RED, OUTPUT);
  pinMode(LED_YELLOW, OUTPUT);
  pinMode(LED_GREEN, OUTPUT);
  pinMode(BUZZER_PIN, OUTPUT);
  pinMode(BUTTON_MENU, INPUT_PULLUP);
  pinMode(BUTTON_OK, INPUT);
  selectSPI(-1);

  Wire.begin(21, 22);
  lcd.init();
  lcd.backlight();
  showMessage("ROLLCALL V1", "Starting...");

  SPI.begin(18, 19, 23);
  initializeRTC();

  selectSPI(SD_CS);
  sdReady = SD.begin(SD_CS, SPI, 10000000);
  if (sdReady && !SD.exists(PENDING_FILE)) {
    File f = SD.open(PENDING_FILE, FILE_WRITE);
    if (f) f.close();
  }
  selectSPI(-1);
  loadAllowlist();

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  showMessage("SYSTEM READY", sdReady ? "Offline ready" : "SD ERROR");
  beep(100, 1);
}

void loop() {
  wifiConnected = (WiFi.status() == WL_CONNECTED);
  if (!wifiConnected && millis() - lastWifiAttempt >= WIFI_RETRY_INTERVAL) {
    lastWifiAttempt = millis();
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  }

  updateLEDs();
  updateLCD();
  processButtons();
  processRFID();
  synchronizeRTC();

  if (wifiConnected && millis() - lastSync >= SYNC_INTERVAL) {
    lastSync = millis();
    syncPending();
  }
}