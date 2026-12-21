#pragma once
#include <Arduino.h>
#include "config.h"

#if LOG_ENABLED
#define LOGF(fmt, ...) Serial.printf(fmt "\n", ##__VA_ARGS__)
#else
#define LOGF(fmt, ...) do {} while (0)
#endif
