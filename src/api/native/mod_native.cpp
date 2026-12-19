// mod_native.cpp - extended WmtkApi for native DLL mods (stripped-down Lua
// API mirror: gameplay/exec/teleport/mem/ImGui shim; no hook registration,
// exports or return values - those stay Lua side)

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>

#include "api/native/mod_native.h"

#include <imgui.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <tuple>

#include "api/common/action_api.h"
#include "api/common/engine_api.h"
#include "api/common/exec_api.h"
#include "api/common/game_api.h"
#include "api/common/input_api.h"
#include "api/common/mixin.h"
#include "core/addr.h"
#include "core/mem.h"
#include "ui/ui.h"

namespace mod_native {
namespace {

std::string g_mod_name;
std::string g_mod_dir;
std::string g_data_dir;
std::string g_conf_path;

const char *api_mod_name() { return g_mod_name.c_str(); }
const char *api_mod_dir() { return g_mod_dir.c_str(); }
const char *api_data_dir() { return g_data_dir.c_str(); }
const char *api_conf_path() { return g_conf_path.c_str(); }

uintptr_t api_addr(const char *name) {
  return name != nullptr ? engine_api::named_addr(name) : 0;
}

double api_exe_base() { return engine_api::exe_base(); }

int api_exec(const char *cmd) {
  return exec_api::exec_dispatch_command(cmd) ? 1 : 0;
}
int api_exec_tsc(const char *cmd) {
  return exec_api::exec_command(cmd) ? 1 : 0;
}
int api_exec_console(const char *cmd) {
  return exec_api::exec_console_command(cmd) ? 1 : 0;
}

int api_teleport(double x, double y, double z, int slot, int set_spawn) {
  return game_api::teleport(x, y, z, slot >= 0 ? slot : -1, set_spawn != 0);
}

int api_get_position(int slot, double *x, double *y, double *z) {
  if (slot < 0)
    return 0;
  auto pos = game_api::get_position(slot);
  if (!pos)
    return 0;
  if (x != nullptr)
    *x = pos->x;
  if (y != nullptr)
    *y = pos->y;
  if (z != nullptr)
    *z = pos->z;
  return 1;
}

int api_player_count() { return game_api::player_count(); }
int api_engine_ready() { return we::engine_ready() ? 1 : 0; }
int api_close_dialogs() { return game_api::close_menu_dialogs(); }
int api_dialog_count() { return game_api::menu_dialog_count(); }

int api_read_u32(uintptr_t addr, uint32_t *out) {
  if (out == nullptr)
    return 0;
  return mem_read<uint32_t>(addr, *out) ? 1 : 0;
}
int api_read_f32(uintptr_t addr, float *out) {
  if (out == nullptr)
    return 0;
  return mem_read<float>(addr, *out) ? 1 : 0;
}
int api_write_u32(uintptr_t addr, uint32_t value) {
  return mem_write<uint32_t>(addr, value) ? 1 : 0;
}
int api_write_f32(uintptr_t addr, float value) {
  return mem_write<float>(addr, value) ? 1 : 0;
}

// --- input action hook

int api_input_block(int slot, int on) {
  return input_api::set_block(slot, on != 0) ? 1 : 0;
}
int api_input_override(int slot, int action, float value) {
  return input_api::set_override(slot, action, value) ? 1 : 0;
}
int api_input_clear(int slot, int action) {
  return input_api::clear_override(slot, action) ? 1 : 0;
}
void api_input_clear_all() { input_api::clear_all(); }
int api_input_get(int slot, int action, float *out_value) {
  auto [enabled, value] = input_api::get_override(slot, action);
  if (out_value != nullptr)
    *out_value = value;
  return enabled ? 1 : 0;
}
int api_input_action_id(const char *name) {
  if (name == nullptr)
    return -1;
  return input_api::action_id(name);
}

int api_action_hook_add(WmtkActionCallback fn) {
  return action_api::add_callback(fn);
}
int api_action_hook_remove(int id) {
  return action_api::remove_callback(id) ? 1 : 0;
}

// --- ImGui C shim

int ui_begin(const char *name, int *open) {
  if (name == nullptr)
    return 0;
  bool p_open = open != nullptr ? (*open != 0) : false;
  bool ret = ImGui::Begin(name, open != nullptr ? &p_open : nullptr);
  if (open != nullptr)
    *open = p_open ? 1 : 0;
  return ret ? 1 : 0;
}
void ui_end() { ImGui::End(); }
void ui_text(const char *text) {
  if (text != nullptr)
    ImGui::TextUnformatted(text);
}
int ui_button(const char *label, double w, double h) {
  if (label == nullptr)
    return 0;
  return ImGui::Button(label,
                       ImVec2(static_cast<float>(w), static_cast<float>(h)))
             ? 1
             : 0;
}
int ui_checkbox(const char *label, int *value) {
  if (label == nullptr || value == nullptr)
    return 0;
  bool v = *value != 0;
  bool changed = ImGui::Checkbox(label, &v);
  *value = v ? 1 : 0;
  return changed ? 1 : 0;
}
int ui_slider_int(const char *label, int *value, int min, int max) {
  if (label == nullptr || value == nullptr)
    return 0;
  return ImGui::SliderInt(label, value, min, max) ? 1 : 0;
}
int ui_slider_float(const char *label, float *value, float min, float max) {
  if (label == nullptr || value == nullptr)
    return 0;
  return ImGui::SliderFloat(label, value, min, max) ? 1 : 0;
}
int ui_input_text(const char *label, char *buf, size_t bufsize) {
  if (label == nullptr || buf == nullptr || bufsize == 0)
    return 0;
  return ImGui::InputText(label, buf, bufsize) ? 1 : 0;
}
int ui_collapsing_header(const char *label) {
  return label != nullptr && ImGui::CollapsingHeader(label) ? 1 : 0;
}
int ui_tree_node(const char *label) {
  return label != nullptr && ImGui::TreeNode(label) ? 1 : 0;
}
void ui_tree_pop() { ImGui::TreePop(); }
void ui_separator() { ImGui::Separator(); }
void ui_same_line() { ImGui::SameLine(); }
void ui_new_line() { ImGui::NewLine(); }
void ui_spacing() { ImGui::Spacing(); }
int ui_is_key_down(int key) {
  return ImGui::IsKeyDown(static_cast<ImGuiKey>(key)) ? 1 : 0;
}
int ui_overlay_open() { return g_show_overlay ? 1 : 0; }

WmtkImGuiApi g_imgui = {
    &ui_begin,        &ui_end,          &ui_text,
    &ui_button,       &ui_checkbox,     &ui_slider_int,
    &ui_slider_float, &ui_input_text,   &ui_collapsing_header,
    &ui_tree_node,    &ui_tree_pop,     &ui_separator,
    &ui_same_line,    &ui_new_line,     &ui_spacing,
    &ui_is_key_down,  &ui_overlay_open,
};

} // namespace

void set_current_mod(const std::string &name, const std::string &dir,
                     const std::string &data_dir,
                     const std::string &conf_path) {
  g_mod_name = name;
  g_mod_dir = dir;
  g_data_dir = data_dir;
  g_conf_path = conf_path;
}

void fill_api(WmtkApi *api) {
  if (api == nullptr)
    return;
  mixin::fill_mod_api(api);
  api->mod_name = &api_mod_name;
  api->mod_dir = &api_mod_dir;
  api->data_dir = &api_data_dir;
  api->conf_path = &api_conf_path;
  api->addr = &api_addr;
  api->exe_base = &api_exe_base;
  api->exec = &api_exec;
  api->exec_tsc = &api_exec_tsc;
  api->exec_console = &api_exec_console;
  api->teleport = &api_teleport;
  api->get_position = &api_get_position;
  api->player_count = &api_player_count;
  api->engine_ready = &api_engine_ready;
  api->close_menu_dialogs = &api_close_dialogs;
  api->menu_dialog_count = &api_dialog_count;
  api->read_u32 = &api_read_u32;
  api->read_f32 = &api_read_f32;
  api->write_u32 = &api_write_u32;
  api->write_f32 = &api_write_f32;
  api->imgui = &g_imgui;
  api->input_block = &api_input_block;
  api->input_override = &api_input_override;
  api->input_clear = &api_input_clear;
  api->input_clear_all = &api_input_clear_all;
  api->input_get = &api_input_get;
  api->input_action_id = &api_input_action_id;
  api->action_hook_add = &api_action_hook_add;
  api->action_hook_remove = &api_action_hook_remove;
}

} // namespace mod_native
