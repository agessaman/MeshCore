#pragma once

#ifndef OTA_DISPLAY_FEEDBACK
#if defined(ESP_PLATFORM) && defined(DISPLAY_CLASS)
#define OTA_DISPLAY_FEEDBACK 1
#else
#define OTA_DISPLAY_FEEDBACK 0
#endif
#endif

#if OTA_DISPLAY_FEEDBACK
#include "OtaDisplayPolicy.h"

namespace OtaDisplay {
enum class Result { Idle, Showing, Dismissed };

void attach(DisplayDriver* display, void (*wake)() = nullptr);
void begin(Source source);
void progress(Source source, uint32_t bytes, uint32_t total);
void finish(Source source, Error error = Error::None);
void cancel(Source source);
bool busy();
void pump();
Result service();
bool restartReady(Source source, uint32_t started);
} // namespace OtaDisplay
#endif
