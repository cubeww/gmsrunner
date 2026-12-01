#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace gms {

enum class LogLevel : std::uint8_t {
    Trace = 0,
    Debug = 1,
    Info = 2,
    Warn = 3,
    Error = 4,
    Off = 5,
};

using LogSink = void (*)(LogLevel level, std::string_view category, std::string_view message);

void set_log_level(LogLevel level);
LogLevel get_log_level();
void set_log_sink(LogSink sink);

void log_message(LogLevel level, std::string_view category, std::string_view message);

void log_trace(std::string_view category, std::string_view message);
void log_debug(std::string_view category, std::string_view message);
void log_info(std::string_view category, std::string_view message);
void log_warn(std::string_view category, std::string_view message);
void log_error(std::string_view category, std::string_view message);

std::string log_format(const char* fmt, ...);

} // namespace gms
