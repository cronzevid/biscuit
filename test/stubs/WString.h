#pragma once
// Minimal host stand-in for Arduino's String, enough for headers that only take it by const ref.

#include <cstdint>
#include <string>

class String {
 public:
  String(const char* s = "") : value(s ? s : "") {}
  const char* c_str() const { return value.c_str(); }
  unsigned int length() const { return static_cast<unsigned int>(value.size()); }

 private:
  std::string value;
};
