#pragma once
#include "Arduino.h"
struct Print {
  virtual ~Print() {}
  virtual size_t write(uint8_t) = 0;
  virtual size_t write(const uint8_t *b, size_t n) {
    for (size_t i = 0; i < n; i++) write(b[i]);
    return n;
  }
  size_t print(const char *s) { return write((const uint8_t *)s, strlen(s)); }
  size_t print(const std::string &s) { return print(s.c_str()); }
  size_t print(int v) { return print(std::to_string(v)); }
};
