#pragma once

#include <sol/sol.hpp>

#include <string>

// Mod parsing/loading: folder/flat mod discovery, per-mod Lua sandbox,
// conf/data APIs, native DLL loading.
namespace mod_runtime {

// Idempotent mod loading init: once the engine globals are live, install
// --trace, load every mod from the mods directory and fire on_init hooks.
// Returns true once mods have loaded.
bool init();

// True once load_all_mods + on_init ran
bool scripts_loaded();

// Load every mod from mods_dir (flat .lua files + folders with _META.lua).
// Fills wmtk.mods and g_mod_hooks. Logs warnings/errors itself.
void load_all_mods(const std::wstring &mods_dir_w);

// Shared global wmtk.* placeholders: called outside a mod context
void warn_no_context(const char *fn, const char *arg = nullptr);

} // namespace mod_runtime
