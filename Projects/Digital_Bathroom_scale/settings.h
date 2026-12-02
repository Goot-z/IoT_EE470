#pragma once
#include <Arduino.h>
// NodeMCU labels and GPIO numbers are documented in README.md.
constexpr uint8_t HX_DATA = D2;
constexpr uint8_t HX_CLOCK = D1;
constexpr uint8_t IR_PIN = D0;
// Momentary ON/OFF button to GND. Release it during boot/reset (GPIO2).
constexpr uint8_t POWER_BUTTON_PIN = D4;
constexpr uint8_t REFILL_PIN = D7;
constexpr uint8_t RED_LED_PIN = D8;
constexpr uint8_t OLED_SDA = D6;
constexpr uint8_t OLED_SCL = D5;
constexpr uint8_t OLED_ADDRESS = 0x3C;
constexpr int OLED_HEIGHT = 64;
constexpr bool IR_ACTIVE_LOW = true;
constexpr float STABLE_RANGE_G = 2.0f;
constexpr uint32_t STABLE_FRESH_MS = 1800;
constexpr float MIN_EAT_G = 3.0f;
constexpr float EMPTY_ON_G = 10.0f;
constexpr float EMPTY_OFF_G = 15.0f;
constexpr uint32_t INACTIVITY_MS = 3000;
constexpr uint32_t SESSION_SETTLE_TIMEOUT_MS = 15000;
constexpr uint32_t MAX_SESSION_MS = 86400000;
constexpr size_t MAX_QUEUED_EVENTS = 32;
