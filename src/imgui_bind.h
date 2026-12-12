#pragma once

#include <sol/sol.hpp>

// Registers the `wmtk.ui` ImGui Lua API. All functions are immediate-mode:
// they must be called from wmtk.on_imgui() while the ImGui frame is open.
namespace wmtk_imgui_bind {

void register_all(sol::state& lua);

} // namespace wmtk_imgui_bind
