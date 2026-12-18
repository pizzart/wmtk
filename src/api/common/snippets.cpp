// snippets.cpp - common snippet file store (.wmtk/snips) and last-command
// memory. Lua chunk execution of snippets stays in api/lua/bind_impl.cpp

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include "api/common/snippets.h"

#include <windows.h>

#include <cstdio>
#include <optional>
#include <string>

#include <spdlog/spdlog.h>

namespace snippets {

// --- Snippet files under <exe dir>/.wmtk/snips ---
// write_snip(name, text) stores arbitrary text (often a Lua snip)
// in .wmtk/snips/<name>; load_snip(name) executes the file when it is valid
// Lua and returns its first return value (true when it returns nothing),
// otherwise returns the file text as a plain string. Missing file -> nil.
// Names may be any string: bytes outside [A-Za-z0-9._-] are %-encoded
// (empty name rejected), so the on-disk name never escapes .wmtk/snips.
// note_last_command (called by the console after each Lua line runs)
// remembers that line in memory only - it never writes files. Lines that
// only call the last-snip helpers stay transparent, so rerunning "last"
// does not replace the remembered command. write_last is the sole writer:
// stores the remembered line as snip "last" (default) or a chosen name
namespace {

std::string snip_dir_path() {
  char exe[MAX_PATH] = {};
  if (GetModuleFileNameA(nullptr, exe, MAX_PATH) == 0) {
    return {};
  }
  std::string dir(exe);
  const std::string::size_type pos = dir.find_last_of("\\/");
  if (pos == std::string::npos) {
    return {};
  }
  dir.resize(pos + 1);
  dir += ".wmtk";
  CreateDirectoryA(dir.c_str(), nullptr);
  dir += "\\snips";
  CreateDirectoryA(dir.c_str(), nullptr);
  return dir;
}

std::string snip_encode(const std::string &name) {
  const bool dot_only = name == "." || name == "..";
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string out;
  for (const unsigned char ch : name) {
    const bool safe = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                      (ch >= '0' && ch <= '9') || ch == '_' || ch == '-' ||
                      (ch == '.' && !dot_only);
    if (safe) {
      out.push_back(static_cast<char>(ch));
    } else {
      out.push_back('%');
      out.push_back(kHex[ch >> 4]);
      out.push_back(kHex[ch & 0xF]);
    }
  }
  return out;
}

std::string snip_path(const std::string &name) {
  const std::string dir = snip_dir_path();
  if (dir.empty()) {
    return {};
  }
  return dir + "\\" + snip_encode(name);
}

bool read_whole_file(const std::string &path, std::string &out) {
  FILE *f = std::fopen(path.c_str(), "rb");
  if (f == nullptr) {
    return false;
  }
  char buf[8192];
  std::size_t n = 0;
  out.clear();
  while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) {
    out.append(buf, n);
  }
  std::fclose(f);
  return true;
}

} // namespace

std::string dir() { return snip_dir_path(); }

std::optional<std::string> write(const std::string &name,
                                 const std::string &text) {
  if (name.empty()) {
    SPDLOG_WARN("wmtk.write_snip: empty name");
    return std::nullopt;
  }
  const std::string path = snip_path(name);
  if (path.empty()) {
    return std::nullopt;
  }
  FILE *f = std::fopen(path.c_str(), "wb");
  if (f == nullptr) {
    SPDLOG_WARN("wmtk.write_snip: cannot open {}", path);
    return std::nullopt;
  }
  const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
  std::fclose(f);
  if (!ok) {
    SPDLOG_WARN("wmtk.write_snip: write failed for {}", path);
    return std::nullopt;
  }
  return path;
}

std::optional<std::string> read(const std::string &name) {
  if (name.empty())
    return std::nullopt;
  std::string text;
  if (!read_whole_file(snip_path(name), text))
    return std::nullopt;
  return text;
}

namespace {

std::string &last_command_store() {
  static std::string last;
  return last;
}

bool is_last_helper_call(const std::string &line) {
  return line.find("write_last") != std::string::npos ||
         line.find(".wl(") != std::string::npos ||
         line.find("load_last") != std::string::npos ||
         line.find(".ll(") != std::string::npos ||
         line.find("last_command") != std::string::npos ||
         line.find(".last(") != std::string::npos ||
         line.find("\"last\"") != std::string::npos ||
         line.find("'last'") != std::string::npos;
}

} // namespace

std::optional<std::string> last_command() {
  const std::string &last = last_command_store();
  if (last.empty())
    return std::nullopt;
  return last;
}

std::optional<std::string> write_last(const std::string &name) {
  if (last_command_store().empty()) {
    SPDLOG_WARN("wmtk.write_last: no command run yet");
    return std::nullopt;
  }
  return write(name, last_command_store());
}

void note_last_command(const std::string &line) {
  if (line.empty() || is_last_helper_call(line))
    return;
  last_command_store() = line;
}

} // namespace snippets
