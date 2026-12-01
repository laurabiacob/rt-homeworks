// Setările tracker-ului și numele topic-urilor MQTT.
//
// Brokerul este partajat de toți studenții. STUDENT trebuie să fie identic cu
// Config.STUDENT din aplicația Java.

#pragma once

#include <Arduino.h>

// Rețeaua Wi-Fi. ESP32-C3 merge doar pe 2.4 GHz. "iot-demo" este rețeaua din
// laborator; acasă puneți aici rețeaua voastră, dar nu o urcați pe GitHub.
const char* const WIFI_SSID = "iot-demo";
const char* const WIFI_PASSWORD = "demo123!";

const char* const BROKER_URI = "mqtt://control.aut.utcluj.ro:11188";

// serverul de la care placa ia ora exactă (SNTP), pentru timestamp-uri
const char* const NTP_SERVER = "pool.ntp.org";

const char* const STUDENT = "laura-iacob";

// ID-ul device-ului: "esp32-" urmat de ultimele 6 cifre hexa ale adresei MAC.
// Se citește la pornire (connection.cpp) și se afișează pe Serial; aplicația
// Java îl primește ca argument.
extern const char* const DEVICE_ID;

// Pinii plăcii ESP32-C3 Super Mini
const int BUTTON_PIN = 9;  // butonul BOOT: LOW cât timp este apăsat (INPUT_PULLUP)
const int LED_PIN = 8;     // LED-ul albastru de pe placă: aprins pe LOW

// perioada taskului LED-ului: 50 ms ajung pentru clipiri de 4 Hz
const uint32_t LED_PERIOD_MS = 50;

// intervalul minim între sosiri pentru taskul sporadic (butonul BOOT)
const uint32_t MIN_INTERARRIVAL_MS = 1000;

// Aplicația trimite o comandă la 5 s; fără nicio comandă de atâta timp,
// placa consideră legătura cu aplicația pierdută.
const uint32_t LINK_TIMEOUT_MS = 30000;

// O poziție de autobuz mai veche de atât nu mai e de încredere.
const int STALE_AGE_S = 90;

// cât stă LED-ul aprins după confirmarea urcării, apoi se stinge
const uint32_t CONFIRMED_SHOW_MS = 2000;

// Scrie în buf topic-ul "ssatr/<STUDENT>/devices/<DEVICE_ID>/<kind>". kind este:
//   "commands"  aplicație -> placă: "BUS <statii> <eta_s> <mers_s> <varsta_s>",
//               "NO_BUS", "CONFIRMED"
//   "event"     placă -> aplicație: "deviceId;timestamp;BOARDED"
inline void make_topic(char* buf, size_t size, const char* kind) {
    snprintf(buf, size, "ssatr/%s/devices/%s/%s", STUDENT, DEVICE_ID, kind);
}
