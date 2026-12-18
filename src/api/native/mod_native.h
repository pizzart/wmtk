#pragma once

#include <wmtk/mod_api.h>

#include <string>

// Extended public API fill + mod context for native DLL mods
namespace mod_native {

void set_current_mod(const std::string &name, const std::string &dir,
                     const std::string &data_dir, const std::string &conf_path);
void fill_api(WmtkApi *api);

} // namespace mod_native
