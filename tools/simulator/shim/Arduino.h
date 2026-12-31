#pragma once
// Just enough of Arduino to run src/face.h on a computer
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>

#define ARDUINO 200
#define PROGMEM
#define F(x) (x)
#define pgm_read_byte(a) (*(const uint8_t *)(a))
#define pgm_read_word(a) (*(const uint16_t *)(a))
#define pgm_read_dword(a) (*(const uint32_t *)(a))
#define constrain(a, l, h) ((a) < (l) ? (l) : ((a) > (h) ? (h) : (a)))
#define radians(d) ((d) * 0.017453292519943295)
typedef bool boolean;
struct __FlashStringHelper;
inline void yield() {}

struct String : std::string {
  using std::string::string;
  String() {}
  String(const std::string &s) : std::string(s) {}
  explicit String(char c) : std::string(1, c) {}
  explicit String(int v) : std::string(std::to_string(v)) {}
  bool isEmpty() const { return empty(); }
};

inline uint32_t millis() {
  using namespace std::chrono;
  static auto started = steady_clock::now();
  return 1000 + duration_cast<milliseconds>(steady_clock::now() - started).count();  // the code uses 0 for "never"
}

// Only one thread here, so locks do nothing
typedef void *SemaphoreHandle_t;
#define portMAX_DELAY 0
#define xSemaphoreTake(lock, wait)
#define xSemaphoreGive(lock)
