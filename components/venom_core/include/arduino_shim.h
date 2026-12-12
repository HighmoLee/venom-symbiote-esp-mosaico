/* Minimal Arduino compatibility layer for the ported simulation modules.
 *
 * The upstream project is an Arduino sketch; the modules we keep only need a
 * handful of helpers, so this shim avoids pulling the whole Arduino core into
 * an ESP-IDF build.
 */
#pragma once

#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <cctype>

#include "esp_timer.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

typedef uint8_t byte;

#ifndef PI
#define PI 3.14159265358979323846f
#endif

static inline uint32_t millis(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static inline uint32_t micros(void)
{
    return (uint32_t)esp_timer_get_time();
}

static inline void delay(uint32_t ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms));
}

static inline long random(long max)
{
    return max <= 0 ? 0 : (long)(esp_random() % (uint32_t)max);
}

static inline long random(long min, long max)
{
    return max <= min ? min : min + (long)(esp_random() % (uint32_t)(max - min));
}

template <typename T> static inline T constrain(T v, T lo, T hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

template <typename T> static inline T map_value(T v, T in_min, T in_max, T out_min, T out_max)
{
    if (in_max == in_min) {
        return out_min;
    }
    return (T)((v - in_min) * (out_max - out_min) / (in_max - in_min) + out_min);
}

/* Upstream's Serial chatter is muted by default. Several calls sit in per-frame
 * paths (for example the SWING grapple re-anchors every frame), and each line
 * lands in the 4 KB ESP-Iris log ring, which then drops the application's own
 * status lines. Build with -DVENOM_SERIAL_LOG=1 to get the original output back
 * when debugging engine behaviour. */
#ifndef VENOM_SERIAL_LOG
#define VENOM_SERIAL_LOG 0
#endif

class SerialShim {
public:
    void begin(unsigned long) {}
    void printf(const char *fmt, ...)
    {
        if (!VENOM_SERIAL_LOG) {
            return;
        }
        va_list args;
        va_start(args, fmt);
        char line[256];
        vsnprintf(line, sizeof(line), fmt, args);
        va_end(args);
        /* strip the trailing newline: ESP_LOG adds its own */
        size_t len = strlen(line);
        while (len && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
            line[--len] = '\0';
        }
        if (len) {
            ::printf("[venom] %s\n", line);
        }
    }
    void println(const char *s = "")
    {
        if (!VENOM_SERIAL_LOG) {
            return;
        }
        ::printf("[venom] %s\n", s);
    }
    void print(const char *s = "")
    {
        if (!VENOM_SERIAL_LOG) {
            return;
        }
        ::fputs(s, stdout);
    }
    void flush() {}
};

static SerialShim Serial;

/* A very small String stand-in: the kept modules only compare and store names. */
class String {
public:
    String() {}
    String(const char *s) : value_(s ? s : "") {}
    String(const std::string &s) : value_(s) {}
    const char *c_str() const { return value_.c_str(); }
    size_t length() const { return value_.size(); }
    bool isEmpty() const { return value_.empty(); }
    String &operator=(const char *s)
    {
        value_ = s ? s : "";
        return *this;
    }
    bool operator==(const char *s) const { return value_ == (s ? s : ""); }
    bool operator==(const String &other) const { return value_ == other.value_; }
    String &operator+=(const char *s)
    {
        value_ += s ? s : "";
        return *this;
    }
    String &operator+=(const String &other)
    {
        value_ += other.value_;
        return *this;
    }
    char operator[](size_t i) const { return i < value_.size() ? value_[i] : '\0'; }
    void toLowerCase()
    {
        for (char &c : value_) { c = (char)tolower((unsigned char)c); }
    }
    void trim()
    {
        size_t b = value_.find_first_not_of(" \t\r\n");
        size_t e = value_.find_last_not_of(" \t\r\n");
        value_ = b == std::string::npos ? "" : value_.substr(b, e - b + 1);
    }
    std::string str() const { return value_; }

private:
    std::string value_;
};
