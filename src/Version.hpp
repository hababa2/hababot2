#pragma once

#define APP_VERSION_MAJOR 1
#define APP_VERSION_MINOR 1
#define APP_VERSION_PATCH 2
#define APP_VERSION_STR   "1.1.2"

#ifndef RC_INVOKED
constexpr const char* APP_VERSION = APP_VERSION_STR;
#endif
