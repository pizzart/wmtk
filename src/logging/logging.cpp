// logging.cpp - spdlog logger setup and custom formatters
// elapsed-since-start %P timestamp, source tag %s (file:line native, Lua tag)

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <chrono>
#include <cstdio>
#include <memory>

#include <spdlog/pattern_formatter.h>
#include <spdlog/sinks/ringbuffer_sink.h>
#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/sinks/wincolor_sink.h>
#include <spdlog/spdlog.h>

#include "logging/logging.h"

namespace {

class elapsed_since_start_formatter final
    : public spdlog::custom_flag_formatter {
public:
  std::unique_ptr<spdlog::custom_flag_formatter> clone() const override {
    return std::make_unique<elapsed_since_start_formatter>(*this);
  }

  void format(const spdlog::details::log_msg &msg, const std::tm &,
              spdlog::memory_buf_t &dest) override {
    const double secs =
        std::chrono::duration<double>(msg.time - start_).count();
    char buf[32];
    const int n = std::snprintf(buf, sizeof(buf), "%.3f", secs);
    for (int i = 0; i < n; i++)
      dest.push_back(buf[i]);
  }

private:
  spdlog::log_clock::time_point start_ = spdlog::log_clock::now();
};

// --- source tag: %s overridden (custom flags win over built-ins in
// pattern_formatter). Native lines print basename:line; Lua lines carry
// a mod tag filename + call-site line (see lua_caller_tag) and print
// tag:line (tag only when line is 0); no filename at all prints "lua"
class source_tag_formatter final : public spdlog::custom_flag_formatter {
public:
  std::unique_ptr<spdlog::custom_flag_formatter> clone() const override {
    return std::make_unique<source_tag_formatter>(*this);
  }

  void format(const spdlog::details::log_msg &msg, const std::tm &,
              spdlog::memory_buf_t &dest) override {
    const char *file = msg.source.filename;
    if (file == nullptr || file[0] == '\0') {
      for (const char *p = "lua"; *p != '\0'; ++p)
        dest.push_back(*p);
      return;
    }
    const char *base = file;
    for (const char *p = file; *p != '\0'; ++p)
      if (*p == '\\' || *p == '/')
        base = p + 1;
    for (const char *p = base; *p != '\0'; ++p)
      dest.push_back(*p);
    if (msg.source.line > 0) {
      dest.push_back(':');
      char buf[16];
      const int n = std::snprintf(buf, sizeof(buf), "%d", msg.source.line);
      for (int i = 0; i < n; i++)
        dest.push_back(buf[i]);
    }
  }
};
} // namespace

namespace logging {

void init() {
  static bool done = false;
  if (done)
    return;
  done = true;

  auto console_sink =
      std::make_shared<spdlog::sinks::wincolor_stdout_sink_mt>();
  auto rotating_file_sink =
      std::make_shared<spdlog::sinks::rotating_file_sink_mt>(
          ".wmtk/logs/wmtk.log", 1024ull * 1024ull * 1024ull, 5, true);
  auto ringbuffer_sink =
      std::make_shared<spdlog::sinks::ringbuffer_sink_mt>(8192);

  auto logger = std::make_shared<spdlog::logger>(spdlog::logger(
      "wmtk_logger", {console_sink, rotating_file_sink, ringbuffer_sink}));
  // %+ pattern minus [%n] logger name, %P = seconds since logger creation
  // (unpadded), %L = stock short level (T/D/I/W/E/C/O),
  // %s = source_tag_formatter (file:line native, [mod:line] Lua)
  spdlog::pattern_formatter::custom_flags custom_flags;
  custom_flags.emplace('P', std::make_unique<elapsed_since_start_formatter>());
  custom_flags.emplace('s', std::make_unique<source_tag_formatter>());
  logger->set_formatter(std::make_unique<spdlog::pattern_formatter>(
      "[%P] [%L] [%s] %v", spdlog::pattern_time_type::local,
      spdlog::details::os::default_eol, std::move(custom_flags)));
  // Logger at trace so the ringbuffer sink captures every line; the
  // console sink carries the user level (Console LogLevel, default info),
  // the file sink is always debug+, and the log view filters by the user
  // level at render time - otherwise lines logged above the then-current
  // level would never appear later
  logger->set_level(spdlog::level::trace);
  console_sink->set_level(spdlog::level::info);
  rotating_file_sink->set_level(spdlog::level::debug); // file always debug+
  ringbuffer_sink->set_level(spdlog::level::trace);
  logger->flush_on(spdlog::level::trace); // real-time logs, even on hang
  spdlog::set_default_logger(logger);
  SPDLOG_DEBUG("wmtk: logging initialized");
  SPDLOG_INFO("Welcome to wmtk!");
}

} // namespace logging
