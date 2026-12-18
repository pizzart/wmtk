#pragma once

#include <cstdint>

// Common engine helper API (named addresses, module base)
namespace engine_api {

uintptr_t named_addr(const char *name);
double exe_base();

} // namespace engine_api
