#pragma once
// Copy to src/secrets.h (never committed), fill in, and flash once by cable.
// The clock saves these to its own memory; released firmware doesn't contain them.
// 2.4 GHz network only: the ESP32 can't see 5 GHz
#define WIFI_SSID "your-network"
#define WIFI_PASS "your-password"
