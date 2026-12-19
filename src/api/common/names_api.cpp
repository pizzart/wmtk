// names_api.cpp - nested named-address tables (wmtk.fns / wmtk.vars)

#include "api/common/names_api.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "core/addr.h"

namespace names_api {

namespace {

// Last top-level scope separator (`::`), ignoring separators inside template
// arguments so class names like DynArray_Z<DataManager_Z<...>::Item,128> stay
// intact
std::size_t last_scope_separator(std::string_view name) {
  std::size_t found = std::string_view::npos;
  int angle_depth = 0;
  for (std::size_t i = 0; i < name.size(); ++i) {
    const char c = name[i];
    if (c == '<') {
      ++angle_depth;
    } else if (c == '>') {
      if (angle_depth > 0)
        --angle_depth;
    } else if (angle_depth == 0 && c == ':' && i + 1 < name.size() &&
               name[i + 1] == ':') {
      found = i;
      ++i;
    }
  }
  return found;
}

sol::table get_or_create_table(sol::state &lua, sol::table &parent,
                               const std::string &key) {
  sol::object existing = parent[key];
  if (existing.valid() && existing.get_type() == sol::type::table)
    return existing.as<sol::table>();
  sol::table child = lua.create_table();
  parent[key] = child;
  return child;
}

void add_name(sol::state &lua, sol::table &fns, sol::table &fns_g,
              sol::table &vars_g, sol::table &vars_l, const char *name,
              we::NamedAddressType type) {
  if (name == nullptr)
    return;
  switch (type) {
  case we::NamedAddressType::Function: {
    const std::string_view full(name);
    const std::size_t sep = last_scope_separator(full);
    if (sep == std::string_view::npos) {
      fns_g[name] = name;
      break;
    }
    const std::string cls(full.substr(0, sep));
    const std::string member(full.substr(sep + 2));
    sol::table class_table = get_or_create_table(lua, fns, cls);
    class_table[member] = name;
    break;
  }
  case we::NamedAddressType::Global:
    vars_g[name] = name;
    break;
  case we::NamedAddressType::Local:
    vars_l[name] = name;
    break;
  }
}

void add_entry(sol::state &lua, sol::table &fns, sol::table &fns_g,
               sol::table &vars_g, sol::table &vars_l,
               const we::NamedAddress &entry) {
  add_name(lua, fns, fns_g, vars_g, vars_l, entry.name, entry.type);
  for (uint16_t i = 0; i < entry.alias_count; ++i)
    add_name(lua, fns, fns_g, vars_g, vars_l, entry.aliases[i], entry.type);
}

} // namespace

void register_all(sol::state &lua) {
  sol::table fns = lua.create_table();
  sol::table fns_g = lua.create_table();
  fns["g"] = fns_g;

  sol::table vars = lua.create_table();
  sol::table vars_g = lua.create_table();
  sol::table vars_l = lua.create_table();
  vars["g"] = vars_g;
  vars["l"] = vars_l;

  for (const auto &entry : we::kNamedAddresses)
    add_entry(lua, fns, fns_g, vars_g, vars_l, entry);

  sol::table wmtk = lua["wmtk"];
  wmtk["fns"] = fns;
  wmtk["vars"] = vars;
}

} // namespace names_api
