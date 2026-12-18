#pragma once

// Logging subsystem: spdlog logger setup (console + rotating file + ringbuffer
// sinks) with elapsed-since-start and source-tag formatters
namespace logging {

// Idempotent: create the default logger and install sinks/formatters
void init();

} // namespace logging
