#pragma once

#include <optional>
#include <string>

// Common snippet store (<exe dir>/.wmtk/snips) + last Lua console command
namespace snippets {

constexpr const char *kSnipDir = ".wmtk/snips";

std::string dir();
std::optional<std::string> write(const std::string &name,
                                 const std::string &text);
std::optional<std::string> read(const std::string &name);

std::optional<std::string> last_command();
std::optional<std::string> write_last(const std::string &name);
void note_last_command(const std::string &line);

} // namespace snippets
