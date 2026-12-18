// engine_api.cpp - common engine helpers: named address resolution

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include "api/common/engine_api.h"

#include <windows.h>

#include "core/addr.h"
#include "core/mem.h"

namespace engine_api {

uintptr_t named_addr(const char *name) {
  we::resolve_exe_module();
  const we::NamedAddress *e = we::find_named(name);
  if (e == nullptr)
    return 0;
  return addr_of(we::at(e->va));
}

double exe_base() {
  if (!we::resolve_exe_module() || we::g_exe_module == nullptr)
    return 0.0;
  return static_cast<double>(addr_of(we::g_exe_module));
}

} // namespace engine_api
