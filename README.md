Rollcall_v1 — Offline-First Smart RFID Attendance System

Rollcall_v1 is an ESP32-based smart attendance management system designed to automate student attendance tracking using RFID technology.

The system consists of an intelligent attendance terminal and a web-based administrator dashboard. The terminal uses an RFID reader to identify students, an LCD to display attendance information, physical buttons for navigation, LEDs and a buzzer for feedback, and an SD card for local attendance storage.

It is designed with an offline-first architecture, allowing attendance records to be captured and stored locally even when internet connectivity is unavailable. Once connectivity is restored, pending records are synchronized with the central server through a batch synchronization API using UUID-based idempotency and retry backoff.

Hardware Components
ESP32 / ESP32-S3 microcontroller
RFID reader and student RFID cards
LCD display
DS1302 Real-Time Clock (RTC)
MicroSD card reader and storage
Physical navigation buttons
Red, yellow and green LED indicators
Buzzer for audio feedback
Key Features
RFID-based student identification.
Real-time attendance recording.
Offline-first attendance collection.
Local SD card storage.
Automatic network reconnection.
Store-and-forward synchronization.
Batch API synchronization.
UUID-based duplicate prevention.
Automatic retry with backoff.
Local timekeeping using DS1302 RTC.
LCD-based user interface.
LED and buzzer feedback.
Web-based administrator dashboard.
Attendance monitoring and reporting.
Device connectivity and synchronization monitoring.
Architecture

Attendance Terminal → Local Storage → Synchronization API → Central Database → Admin Dashboard

Project Goal

To provide a reliable, affordable and practical attendance management solution that continues working even in environments with unreliable internet connectivity.