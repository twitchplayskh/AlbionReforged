// Albion Reforged (Fable: The Lost Chapters)
// Minimal thread-safe log written next to Fable.exe (FableVulkanEnhanced.log).
#pragma once
#include <cstdarg>

namespace fve {

void LogInit();                       // safe in DllMain: kernel32 only
void Log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void LogV(const char* fmt, va_list ap);
void LogFlush();

}  // namespace fve

#define FVE_LOG(...) ::fve::Log(__VA_ARGS__)
