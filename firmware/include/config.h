#pragma once

// SPI & RFID / SD
#define RFID_SS   5
#define RFID_RST  4
#define SD_CS     15

// RTC DS1302 (3-wire)
#define RTC_IO    33
#define RTC_SCLK  25
#define RTC_CE    26

// I2C LCD
#define LCD_ADDRESS 0x27
#define LCD_COLUMNS 16
#define LCD_ROWS    2

// LEDs, Buzzer, Buttons
#define LED_RED     14
#define LED_YELLOW  12
#define LED_GREEN   27
#define BUZZER_PIN  13

#define BUTTON_MENU 32
#define BUTTON_OK   34

// Network & Backend
#define WIFI_SSID     "YOUR_WIFI_SSID"
#define WIFI_PASSWORD "YOUR_WIFI_PASSWORD"
#define API_URL       "https://your-server.example/api/v1/rollcall/batch"
#define DEVICE_ID     "ROLLCALL-GATE-01"

// SD Files & Limits
#define PENDING_FILE        "/pending.jsonl"
#define TEMP_FILE           "/pending.tmp"
#define ALLOWLIST_FILE      "/allowlist.csv"
#define BLOCKED_FILE        "/blocked.jsonl"
#define MAX_ALLOWLIST       256
#define MAX_BATCH_SIZE      20

// Timing (ms)
#define RFID_DEBOUNCE       2000
#define LCD_REFRESH         500
#define WIFI_RETRY_INTERVAL 10000
#define SYNC_INTERVAL       30000
