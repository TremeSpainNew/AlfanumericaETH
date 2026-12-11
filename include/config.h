#pragma once

#include <stdint.h>

namespace Config {
constexpr uint8_t ledPin = 10;
constexpr uint8_t ethernetCs = 16;
constexpr uint8_t ethernetSck = 15;
constexpr uint8_t ethernetMiso = 14;
constexpr uint8_t ethernetMosi = 13;

constexpr uint32_t color = 0xFFB000;
}

#if __has_include("wifi_test.h")
#include "wifi_test.h"
#else
namespace Config {
constexpr char wifiSsid[] = "";
constexpr char wifiPassword[] = "";
}
#endif
