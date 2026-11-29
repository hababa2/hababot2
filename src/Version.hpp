#pragma once

#define APP_VERSION_MAJOR 0
#define APP_VERSION_MINOR 0
#define APP_VERSION_PATCH 0
#define APP_VERSION_STR   "0.0.0"

#ifndef RC_INVOKED
constexpr const char* APP_VERSION = APP_VERSION_STR;
#endif
