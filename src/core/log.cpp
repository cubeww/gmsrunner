#include "core/log.h"

#include <cstdarg>
#include <cstdio>
#include <vector>

namespace gms {

namespace {

LogLevel g_log_level = LogLevel::Info;
LogSink g_log_sink = nullptr;

const char* level_tag(LogLevel level) {
    switch (level) {
        case LogLevel::Trace: return "TRACE";
        case LogLevel::Debug: return "DEBUG";
        case LogLevel::Info:  return "INFO ";
        case LogLevel::Warn:  return "WARN ";
        case LogLevel::Error: return "ERROR";
        case LogLevel::Off:   return "OFF  ";
    }
    return "?????";
}

void default_log_sink(LogLevel level, std::string_view category, std::string_view message) {
    FILE* out = (level >= LogLevel::Warn) ? stderr : stdout;
    std::fprintf(
        out,
        "[%s][%.*s] %.*s\n",
        level_tag(level),
        static_cast<int>(category.size()),
        category.data(),
        static_cast<int>(message.size()),
        message.data());
    std::fflush(out);
}

} // namespace

void set_log_level(LogLevel level) {
    g_log_level = level;
}

LogLevel get_log_level() {
    return g_log_level;
}

void set_log_sink(LogSink sink) {
    g_log_sink = sink;
}

void log_message(LogLevel level, std::string_view category, std::string_view message) {
    if (level < g_log_level || level == LogLevel::Off) {
        return;
    }
    if (g_log_sink != nullptr) {
        g_log_sink(level, category, message);
    } else {
        default_log_sink(level, category, message);
    }
}

void log_trace(std::string_view category, std::string_view message) {
    log_message(LogLevel::Trace, category, message);
}

void log_debug(std::string_view category, std::string_view message) {
    log_message(LogLevel::Debug, category, message);
}

void log_info(std::string_view category, std::string_view message) {
    log_message(LogLevel::Info, category, message);
}

void log_warn(std::string_view category, std::string_view message) {
    log_message(LogLevel::Warn, category, message);
}

void log_error(std::string_view category, std::string_view message) {
    log_message(LogLevel::Error, category, message);
}

std::string log_format(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    va_list args_copy;
    va_copy(args_copy, args);
    const int needed = std::vsnprintf(nullptr, 0, fmt, args);
    va_end(args);

    if (needed <= 0) {
        va_end(args_copy);
        return {};
    }

    std::string result(static_cast<std::size_t>(needed), '\0');
    std::vsnprintf(result.data(), result.size() + 1, fmt, args_copy);
    va_end(args_copy);
    return result;
}

} // namespace gms
