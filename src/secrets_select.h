// The installation's values: include/secrets.h, or the placeholders of the example.
#pragma once
#if __has_include("secrets.h")
#include "secrets.h"
#else
#warning "include/secrets.h missing: building with the placeholders of include/secrets.example.h"
#include "secrets.example.h"
#endif

#if !defined(CELL_APN) || !defined(OTA_URL_PREFIX)
#error "include/secrets.h is older than include/secrets.example.h: add CELL_APN and OTA_URL_PREFIX to it"
#endif
