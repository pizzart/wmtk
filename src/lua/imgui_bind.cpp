// wmtk.ui - ImGui bindings for mods (call from wmtk.on_imgui inside a frame)
// Value widgets return (changed, value) - assign the result back. text()
// takes a string.format format string; colors accept {r,g,b,a} tables or
// numbers

#include "imgui_bind.h"

#include "mem.h"

#include "imgui.h"

#include <sol/sol.hpp>

#include <cfloat>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>

using std::string;

namespace {
// helpers
bool ui_ready() { return ImGui::GetCurrentContext() != nullptr; }

double obj_num(const sol::object &o, double def = 0.0) {
  if (o.is<double>())
    return o.as<double>();
  if (o.is<int>())
    return to_num(o.as<int>());
  if (o.is<int64_t>())
    return to_num(o.as<int64_t>());
  return def;
}

int obj_int(const sol::object &o, int def = 0) {
  return static_cast<int>(obj_num(o, def));
}
// key names -> ImGuiKey
const std::unordered_map<string, ImGuiKey> &key_names() {
  static const std::unordered_map<string, ImGuiKey> m = [] {
    std::unordered_map<string, ImGuiKey> t;
    auto add = [&t](const char *name, ImGuiKey k) { t[name] = k; };
    add("escape", ImGuiKey_Escape);
    add("esc", ImGuiKey_Escape);
    add("enter", ImGuiKey_Enter);
    add("return", ImGuiKey_Enter);
    add("tab", ImGuiKey_Tab);
    add("space", ImGuiKey_Space);
    add("backspace", ImGuiKey_Backspace);
    add("delete", ImGuiKey_Delete);
    add("del", ImGuiKey_Delete);
    add("insert", ImGuiKey_Insert);
    add("ins", ImGuiKey_Insert);
    add("home", ImGuiKey_Home);
    add("end", ImGuiKey_End);
    add("page_up", ImGuiKey_PageUp);
    add("page_down", ImGuiKey_PageDown);
    add("up", ImGuiKey_UpArrow);
    add("down", ImGuiKey_DownArrow);
    add("left", ImGuiKey_LeftArrow);
    add("right", ImGuiKey_RightArrow);
    add("menu", ImGuiKey_Menu);
    add("left_ctrl", ImGuiKey_LeftCtrl);
    add("lctrl", ImGuiKey_LeftCtrl);
    add("left_shift", ImGuiKey_LeftShift);
    add("lshift", ImGuiKey_LeftShift);
    add("left_alt", ImGuiKey_LeftAlt);
    add("lalt", ImGuiKey_LeftAlt);
    add("left_super", ImGuiKey_LeftSuper);
    add("lsuper", ImGuiKey_LeftSuper);
    add("right_ctrl", ImGuiKey_RightCtrl);
    add("rctrl", ImGuiKey_RightCtrl);
    add("right_shift", ImGuiKey_RightShift);
    add("rshift", ImGuiKey_RightShift);
    add("right_alt", ImGuiKey_RightAlt);
    add("ralt", ImGuiKey_RightAlt);
    add("right_super", ImGuiKey_RightSuper);
    add("rsuper", ImGuiKey_RightSuper);
    add("caps_lock", ImGuiKey_CapsLock);
    add("num_lock", ImGuiKey_NumLock);
    add("scroll_lock", ImGuiKey_ScrollLock);
    add("pause", ImGuiKey_Pause);
    add("print_screen", ImGuiKey_PrintScreen);
    add("mouse_left", ImGuiKey_MouseLeft);
    add("mouse_right", ImGuiKey_MouseRight);
    add("mouse_middle", ImGuiKey_MouseMiddle);
    add("mouse_x1", ImGuiKey_MouseX1);
    add("mouse_x2", ImGuiKey_MouseX2);
    add("mouse_wheel_x", ImGuiKey_MouseWheelX);
    add("mouse_wheel_y", ImGuiKey_MouseWheelY);
    add("grave", ImGuiKey_GraveAccent);
    add("tilde", ImGuiKey_GraveAccent);
    add("minus", ImGuiKey_Minus);
    add("equal", ImGuiKey_Equal);
    add("left_bracket", ImGuiKey_LeftBracket);
    add("right_bracket", ImGuiKey_RightBracket);
    add("backslash", ImGuiKey_Backslash);
    add("semicolon", ImGuiKey_Semicolon);
    add("apostrophe", ImGuiKey_Apostrophe);
    add("comma", ImGuiKey_Comma);
    add("period", ImGuiKey_Period);
    add("slash", ImGuiKey_Slash);
    add("oem102", ImGuiKey_Oem102);
    for (int i = 0; i < 26; ++i) {
      char n[2] = {static_cast<char>('a' + i), 0};
      add(n, static_cast<ImGuiKey>(ImGuiKey_A + i));
    }
    for (int i = 0; i < 10; ++i) {
      char n[2] = {static_cast<char>('0' + i), 0};
      add(n, static_cast<ImGuiKey>(ImGuiKey_0 + i));
    }
    for (int i = 1; i <= 12; ++i) {
      char n[8];
      snprintf(n, sizeof(n), "f%d", i);
      add(n, static_cast<ImGuiKey>(ImGuiKey_F1 + i - 1));
    }
    add("none", ImGuiKey_None);
    add("named_key_begin", ImGuiKey_NamedKey_BEGIN);
    add("left_arrow", ImGuiKey_LeftArrow);
    add("right_arrow", ImGuiKey_RightArrow);
    add("up_arrow", ImGuiKey_UpArrow);
    add("down_arrow", ImGuiKey_DownArrow);
    add("f13", ImGuiKey_F13);
    add("f19", ImGuiKey_F19);
    add("grave_accent", ImGuiKey_GraveAccent);
    add("keypad0", ImGuiKey_Keypad0);
    add("keypad5", ImGuiKey_Keypad5);
    add("keypad_decimal", ImGuiKey_KeypadDecimal);
    add("keypad_divide", ImGuiKey_KeypadDivide);
    add("keypad_multiply", ImGuiKey_KeypadMultiply);
    add("keypad_subtract", ImGuiKey_KeypadSubtract);
    add("keypad_add", ImGuiKey_KeypadAdd);
    add("keypad_enter", ImGuiKey_KeypadEnter);
    add("keypad_equal", ImGuiKey_KeypadEqual);
    add("app_back", ImGuiKey_AppBack);
    add("app_forward", ImGuiKey_AppForward);
    add("gamepad_start", ImGuiKey_GamepadStart);
    add("gamepad_back", ImGuiKey_GamepadBack);
    add("gamepad_face_left", ImGuiKey_GamepadFaceLeft);
    add("gamepad_face_right", ImGuiKey_GamepadFaceRight);
    add("gamepad_face_up", ImGuiKey_GamepadFaceUp);
    add("gamepad_face_down", ImGuiKey_GamepadFaceDown);
    add("gamepad_dpad_left", ImGuiKey_GamepadDpadLeft);
    add("gamepad_dpad_right", ImGuiKey_GamepadDpadRight);
    add("gamepad_dpad_up", ImGuiKey_GamepadDpadUp);
    add("gamepad_dpad_down", ImGuiKey_GamepadDpadDown);
    add("gamepad_l1", ImGuiKey_GamepadL1);
    add("gamepad_r1", ImGuiKey_GamepadR1);
    add("gamepad_l2", ImGuiKey_GamepadL2);
    add("gamepad_r2", ImGuiKey_GamepadR2);
    add("gamepad_l3", ImGuiKey_GamepadL3);
    add("gamepad_r3", ImGuiKey_GamepadR3);
    add("gamepad_l_stick_left", ImGuiKey_GamepadLStickLeft);
    add("gamepad_l_stick_right", ImGuiKey_GamepadLStickRight);
    add("gamepad_l_stick_up", ImGuiKey_GamepadLStickUp);
    add("gamepad_l_stick_down", ImGuiKey_GamepadLStickDown);
    add("gamepad_r_stick_left", ImGuiKey_GamepadRStickLeft);
    add("gamepad_r_stick_right", ImGuiKey_GamepadRStickRight);
    add("gamepad_r_stick_up", ImGuiKey_GamepadRStickUp);
    add("gamepad_r_stick_down", ImGuiKey_GamepadRStickDown);
    add("reserved_for_mod_ctrl", ImGuiKey_ReservedForModCtrl);
    add("named_key_end", ImGuiKey_NamedKey_END);
    add("named_key_count", ImGuiKey_NamedKey_COUNT);
    add("mod_none", ImGuiMod_None);
    add("mod_ctrl", ImGuiMod_Ctrl);
    add("mod_shift", ImGuiMod_Shift);
    add("mod_alt", ImGuiMod_Alt);
    add("mod_super", ImGuiMod_Super);
    add("count", ImGuiKey_COUNT);
    add("mod_shortcut", ImGuiMod_Shortcut);
    add("mod_mask", ImGuiMod_Mask_);
    return t;
  }();
  return m;
}

ImGuiKey as_key(const sol::object &k) {
  if (k.is<double>() || k.is<int>() || k.is<int64_t>())
    return static_cast<ImGuiKey>(static_cast<int>(obj_num(k)));
  if (!k.is<string>())
    return ImGuiKey_None;
  auto s = k.as<string>();
  for (auto &c : s)
    c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
  auto it = key_names().find(s);
  return it != key_names().end() ? it->second : ImGuiKey_None;
}
// InputText buffer slots (persistent per label)
struct InputSlot {
  string buf;       // raw buffer handed to ImGui (capacity incl. NUL)
  string committed; // last text we returned to Lua
};

std::unordered_map<string, InputSlot> &input_slots() {
  static std::unordered_map<string, InputSlot> m;
  return m;
}

std::tuple<bool, string> input_text_run(const string &label,
                                        const string *value, int flags,
                                        const ImVec2 &size, const char *hint,
                                        bool multiline) {
  if (!ui_ready())
    return {false, value ? *value : string()};

  InputSlot &slot = input_slots()[label];

  // External change: Lua passed a value different from what we last
  // returned -> adopt it (resets cursor, correct for programmatic set)
  if (value != nullptr && *value != slot.committed) {
    slot.buf.assign(*value);
    slot.committed = *value;
  }
  if (slot.buf.empty())
    slot.buf.assign(256, '\0');

  // Ensure spare room so typing isn't truncated at the old length
  size_t len = strnlen(slot.buf.data(), slot.buf.size());
  size_t want = std::max<size_t>(256, len + 64);
  if (slot.buf.size() < want)
    slot.buf.resize(want, '\0');
  slot.buf[len] = '\0';

  ImGuiInputTextFlags f = static_cast<ImGuiInputTextFlags>(flags);
  bool changed;
  if (multiline) {
    changed = ImGui::InputTextMultiline(label.c_str(), slot.buf.data(),
                                        slot.buf.size(), size, f);
  } else if (hint != nullptr) {
    changed = ImGui::InputTextWithHint(label.c_str(), hint, slot.buf.data(),
                                       slot.buf.size(), f);
  } else {
    changed =
        ImGui::InputText(label.c_str(), slot.buf.data(), slot.buf.size(), f);
  }

  size_t n = strnlen(slot.buf.data(), slot.buf.size());
  slot.committed.assign(slot.buf.data(), n);
  return {changed, slot.committed};
}

// Pulls an optional string `value` arg out of a sol::optional<sol::object>
const string *opt_str(sol::optional<sol::object> &value, string &storage) {
  if (value && value->is<string>()) {
    storage = value->as<string>();
    return &storage;
  }
  return nullptr;
}
// registration
} // namespace

namespace wmtk_imgui_bind {

void register_all(sol::state &lua) {
  sol::object existing = lua["wmtk"];
  sol::table wmtk;
  if (existing.is<sol::table>())
    wmtk = existing.as<sol::table>();
  else {
    wmtk = lua.create_table();
    lua["wmtk"] = wmtk;
  }

  auto ui = lua.create_table();
  wmtk["ui"] = ui;

  // --- windows
  ui.set_function(
      "begin", [](const sol::object &name, sol::optional<int> flags) {
        if (!ui_ready())
          return false;
        return ImGui::Begin(name.as<string>().c_str(), nullptr,
                            static_cast<ImGuiWindowFlags>(flags.value_or(0)));
      });
  ui.set_function("end_", [] {
    if (ui_ready())
      ImGui::End();
  });
  ui.set_function("is_window_appearing",
                  [] { return ui_ready() && ImGui::IsWindowAppearing(); });

  ui.set_function(
      "begin_child", [](const sol::object &id, sol::optional<double> w,
                        sol::optional<double> h, sol::optional<bool> border,
                        sol::optional<int> flags) {
        if (!ui_ready())
          return false;
        ImGuiChildFlags cf = border.value_or(false) ? ImGuiChildFlags_Border
                                                    : ImGuiChildFlags_None;
        return ImGui::BeginChild(
            id.as<string>().c_str(),
            ImVec2(static_cast<float>(w.value_or(0)),
                   static_cast<float>(h.value_or(0))),
            cf, static_cast<ImGuiWindowFlags>(flags.value_or(0)));
      });
  ui.set_function("end_child", [] {
    if (ui_ready())
      ImGui::EndChild();
  });

  ui.set_function(
      "set_next_window_pos",
      [](const sol::object &x, const sol::object &y, sol::optional<int> cond) {
        if (!ui_ready())
          return;
        ImGui::SetNextWindowPos(ImVec2(static_cast<float>(obj_num(x)),
                                       static_cast<float>(obj_num(y))),
                                static_cast<ImGuiCond>(cond.value_or(0)));
      });
  ui.set_function(
      "set_next_window_size",
      [](const sol::object &w, const sol::object &h, sol::optional<int> cond) {
        if (!ui_ready())
          return;
        ImGui::SetNextWindowSize(ImVec2(static_cast<float>(obj_num(w)),
                                        static_cast<float>(obj_num(h))),
                                 static_cast<ImGuiCond>(cond.value_or(0)));
      });
  ui.set_function("set_next_window_collapsed",
                  [](bool c, sol::optional<int> cond) {
                    if (ui_ready())
                      ImGui::SetNextWindowCollapsed(
                          c, static_cast<ImGuiCond>(cond.value_or(0)));
                  });
  ui.set_function("set_next_window_focus", [] {
    if (ui_ready())
      ImGui::SetNextWindowFocus();
  });
  ui.set_function("set_next_window_bg_alpha", [](double a) {
    if (ui_ready())
      ImGui::SetNextWindowBgAlpha(static_cast<float>(a));
  });
  ui.set_function("set_next_window_scroll", [](double x, double y) {
    if (ui_ready())
      ImGui::SetNextWindowScroll(
          ImVec2(static_cast<float>(x), static_cast<float>(y)));
  });

  // --- widgets
  ui.set_function("button", [](const sol::object &label,
                               sol::optional<double> w,
                               sol::optional<double> h) {
    if (!ui_ready())
      return false;
    return ImGui::Button(label.as<string>().c_str(),
                         ImVec2(static_cast<float>(w.value_or(0)),
                                static_cast<float>(h.value_or(0))));
  });
  ui.set_function("small_button", [](const sol::object &label) {
    return ui_ready() && ImGui::SmallButton(label.as<string>().c_str());
  });
  ui.set_function("arrow_button",
                  [](const sol::object &id, const sol::object &dir) {
                    if (!ui_ready())
                      return false;
                    static const std::unordered_map<string, ImGuiDir> dirs = {
                        {"left", ImGuiDir_Left},
                        {"right", ImGuiDir_Right},
                        {"up", ImGuiDir_Up},
                        {"down", ImGuiDir_Down},
                    };
                    ImGuiDir d = ImGuiDir_Left;
                    if (dir.is<string>()) {
                      auto it = dirs.find(dir.as<string>());
                      d = it != dirs.end() ? it->second : ImGuiDir_Left;
                    } else {
                      d = static_cast<ImGuiDir>(obj_int(dir));
                    }
                    return ImGui::ArrowButton(id.as<string>().c_str(), d);
                  });
  ui.set_function("checkbox", [](const sol::object &label, bool v) {
    if (!ui_ready())
      return v;
    bool b = v;
    ImGui::Checkbox(label.as<string>().c_str(), &b);
    return b;
  });
  ui.set_function("radio_button", [](const sol::object &label, bool active) {
    return ui_ready() && ImGui::RadioButton(label.as<string>().c_str(), active);
  });
  ui.set_function("radio_button_int", [](const sol::object &label,
                                         const sol::object &v,
                                         const sol::object &btn) {
    int cur = obj_int(v);
    if (ui_ready() &&
        ImGui::RadioButton(label.as<string>().c_str(), cur == obj_int(btn)))
      cur = obj_int(btn);
    return cur;
  });
  ui.set_function("selectable",
                  [](const sol::object &label, sol::optional<bool> selected,
                     sol::optional<double> w, sol::optional<double> h,
                     sol::optional<int> flags) {
                    if (!ui_ready())
                      return false;
                    return ImGui::Selectable(
                        label.as<string>().c_str(), selected.value_or(false),
                        static_cast<ImGuiSelectableFlags>(flags.value_or(0)),
                        ImVec2(static_cast<float>(w.value_or(0)),
                               static_cast<float>(h.value_or(0))));
                  });
  ui.set_function("progress_bar", [](double fraction, sol::optional<double> w,
                                     sol::optional<double> h,
                                     sol::optional<sol::object> overlay) {
    if (!ui_ready())
      return;
    const string ov_s =
        overlay && overlay->is<string>() ? overlay->as<string>() : string();
    const char *ov = overlay && overlay->is<string>() ? ov_s.c_str() : nullptr;
    ImGui::ProgressBar(static_cast<float>(fraction),
                       ImVec2(static_cast<float>(w.value_or(-FLT_MIN)),
                              static_cast<float>(h.value_or(0))),
                       ov);
  });
  ui.set_function("bullet", [] {
    if (ui_ready())
      ImGui::Bullet();
  });
  ui.set_function("separator", [] {
    if (ui_ready())
      ImGui::Separator();
  });
  ui.set_function("spacing", [] {
    if (ui_ready())
      ImGui::Spacing();
  });
  ui.set_function("dummy", [](double w, double h) {
    if (ui_ready())
      ImGui::Dummy(ImVec2(static_cast<float>(w), static_cast<float>(h)));
  });
  ui.set_function("indent", [](sol::optional<double> w) {
    if (ui_ready())
      ImGui::Indent(static_cast<float>(w.value_or(0)));
  });
  ui.set_function("unindent", [](sol::optional<double> w) {
    if (ui_ready())
      ImGui::Unindent(static_cast<float>(w.value_or(0)));
  });
  ui.set_function("same_line", [](sol::optional<double> offset,
                                  sol::optional<double> spacing) {
    if (ui_ready())
      ImGui::SameLine(static_cast<float>(offset.value_or(0)),
                      static_cast<float>(spacing.value_or(-1)));
  });
  ui.set_function("new_line", [] {
    if (ui_ready())
      ImGui::NewLine();
  });

  ui.set_function("tree_node",
                  [](const sol::object &label, sol::optional<int> flags) {
                    if (!ui_ready())
                      return false;
                    return ImGui::TreeNodeEx(
                        label.as<string>().c_str(),
                        static_cast<ImGuiTreeNodeFlags>(flags.value_or(0)));
                  });
  ui.set_function("tree_pop", [] {
    if (ui_ready())
      ImGui::TreePop();
  });
  ui.set_function("collapsing_header",
                  [](const sol::object &label, sol::optional<int> flags) {
                    if (!ui_ready())
                      return false;
                    return ImGui::CollapsingHeader(
                        label.as<string>().c_str(),
                        static_cast<ImGuiTreeNodeFlags>(flags.value_or(0)));
                  });

  // --- text (Lua-wrapped for string.format)
  ui.set_function("_text", [](const sol::object &s) {
    if (ui_ready())
      ImGui::TextUnformatted(s.as<string>().c_str());
  });
  ui.set_function(
      "_text_colored",
      [](const sol::object &r, const sol::object &g, const sol::object &b,
         const sol::object &a, const sol::object &s) {
        if (!ui_ready())
          return;
        ImGui::TextColored(ImVec4(static_cast<float>(obj_num(r)),
                                  static_cast<float>(obj_num(g)),
                                  static_cast<float>(obj_num(b)),
                                  static_cast<float>(obj_num(a, 1))),
                           "%s", s.as<string>().c_str());
      });
  ui.set_function("_text_disabled", [](const sol::object &s) {
    if (ui_ready())
      ImGui::TextDisabled("%s", s.as<string>().c_str());
  });
  ui.set_function("_text_wrapped", [](const sol::object &s) {
    if (ui_ready())
      ImGui::TextWrapped("%s", s.as<string>().c_str());
  });
  ui.set_function("_bullet_text", [](const sol::object &s) {
    if (ui_ready())
      ImGui::BulletText("%s", s.as<string>().c_str());
  });
  ui.set_function("_label_text",
                  [](const sol::object &label, const sol::object &s) {
                    if (ui_ready())
                      ImGui::LabelText(label.as<string>().c_str(), "%s",
                                       s.as<string>().c_str());
                  });
  ui.set_function("_separator_text", [](const sol::object &label) {
    if (ui_ready())
      ImGui::SeparatorText(label.as<string>().c_str());
  });

  // color arg unpacker: table {r,g,b,a}/{x,y,z,w}/{1..4} or r,g,b[,a] numbers
  ui.set_function("_unpack_color",
                  [](const sol::object &a, sol::optional<sol::object> b,
                     sol::optional<sol::object> c,
                     sol::optional<sol::object> d) {
                    double r = 0, g = 0, bl = 0, al = 1;
                    if (a.is<sol::table>()) {
                      auto t = a.as<sol::table>();
                      r = obj_num(t["r"], obj_num(t["x"], obj_num(t[1])));
                      g = obj_num(t["g"], obj_num(t["y"], obj_num(t[2])));
                      bl = obj_num(t["b"], obj_num(t["z"], obj_num(t[3])));
                      al = obj_num(t["a"], obj_num(t["w"], obj_num(t[4], 1)));
                    } else {
                      r = obj_num(a);
                      g = b ? obj_num(*b) : 0;
                      bl = c ? obj_num(*c) : 0;
                      al = d ? obj_num(*d) : 1;
                    }
                    return std::make_tuple(r, g, bl, al);
                  });

  // --- value widgets
  ui.set_function(
      "slider_float",
      [](const sol::object &label, const sol::object &v,
         const sol::object &vmin, const sol::object &vmax,
         sol::optional<sol::object> format, sol::optional<int> flags) {
        float f = static_cast<float>(obj_num(v));
        const string fmt_s =
            format && format->is<string>() ? format->as<string>() : "%.3f";
        const char *fmt = fmt_s.c_str();
        bool changed =
            ui_ready() && ImGui::SliderFloat(
                              label.as<string>().c_str(), &f,
                              static_cast<float>(obj_num(vmin)),
                              static_cast<float>(obj_num(vmax)), fmt,
                              static_cast<ImGuiSliderFlags>(flags.value_or(0)));
        return std::make_tuple(changed, to_num(f));
      });
  ui.set_function(
      "slider_int",
      [](const sol::object &label, const sol::object &v,
         const sol::object &vmin, const sol::object &vmax,
         sol::optional<sol::object> format, sol::optional<int> flags) {
        int i = obj_int(v);
        const string fmt_s =
            format && format->is<string>() ? format->as<string>() : "%d";
        const char *fmt = fmt_s.c_str();
        bool changed =
            ui_ready() &&
            ImGui::SliderInt(label.as<string>().c_str(), &i, obj_int(vmin),
                             obj_int(vmax), fmt,
                             static_cast<ImGuiSliderFlags>(flags.value_or(0)));
        return std::make_tuple(changed, i);
      });
  ui.set_function(
      "drag_float",
      [](const sol::object &label, const sol::object &v,
         sol::optional<double> speed, sol::optional<double> vmin,
         sol::optional<double> vmax, sol::optional<sol::object> format,
         sol::optional<int> flags) {
        float f = static_cast<float>(obj_num(v));
        const string fmt_s =
            format && format->is<string>() ? format->as<string>() : "%.3f";
        const char *fmt = fmt_s.c_str();
        bool changed =
            ui_ready() &&
            ImGui::DragFloat(label.as<string>().c_str(), &f,
                             static_cast<float>(speed.value_or(1)),
                             static_cast<float>(vmin.value_or(0)),
                             static_cast<float>(vmax.value_or(0)), fmt,
                             static_cast<ImGuiSliderFlags>(flags.value_or(0)));
        return std::make_tuple(changed, to_num(f));
      });
  ui.set_function(
      "drag_int", [](const sol::object &label, const sol::object &v,
                     sol::optional<double> speed, sol::optional<int> vmin,
                     sol::optional<int> vmax, sol::optional<sol::object> format,
                     sol::optional<int> flags) {
        int i = obj_int(v);
        const string fmt_s =
            format && format->is<string>() ? format->as<string>() : "%d";
        const char *fmt = fmt_s.c_str();
        bool changed =
            ui_ready() &&
            ImGui::DragInt(label.as<string>().c_str(), &i,
                           static_cast<float>(speed.value_or(1)),
                           vmin.value_or(0), vmax.value_or(0), fmt,
                           static_cast<ImGuiSliderFlags>(flags.value_or(0)));
        return std::make_tuple(changed, i);
      });
  ui.set_function(
      "input_float",
      [](const sol::object &label, const sol::object &v,
         sol::optional<double> step, sol::optional<double> step_fast,
         sol::optional<sol::object> format, sol::optional<int> flags) {
        float f = static_cast<float>(obj_num(v));
        const string fmt_s =
            format && format->is<string>() ? format->as<string>() : "%.3f";
        const char *fmt = fmt_s.c_str();
        bool changed = ui_ready() &&
                       ImGui::InputFloat(
                           label.as<string>().c_str(), &f,
                           static_cast<float>(step.value_or(0)),
                           static_cast<float>(step_fast.value_or(0)), fmt,
                           static_cast<ImGuiInputTextFlags>(flags.value_or(0)));
        return std::make_tuple(changed, to_num(f));
      });
  ui.set_function("input_int", [](const sol::object &label,
                                  const sol::object &v, sol::optional<int> step,
                                  sol::optional<int> step_fast,
                                  sol::optional<int> flags) {
    int i = obj_int(v);
    bool changed =
        ui_ready() &&
        ImGui::InputInt(label.as<string>().c_str(), &i, step.value_or(1),
                        step_fast.value_or(100),
                        static_cast<ImGuiInputTextFlags>(flags.value_or(0)));
    return std::make_tuple(changed, i);
  });

  // input_text(label, value?, flags?) -> changed, text
  ui.set_function("input_text", [](const sol::object &label,
                                   sol::optional<sol::object> value,
                                   sol::optional<int> flags) {
    string v;
    return input_text_run(label.as<string>(), opt_str(value, v),
                          flags.value_or(0), ImVec2(0, 0), nullptr, false);
  });
  // input_text_with_hint(label, hint, value?, flags?) -> changed, text
  ui.set_function("input_text_with_hint",
                  [](const sol::object &label, const sol::object &hint,
                     sol::optional<sol::object> value,
                     sol::optional<int> flags) {
                    string v;
                    return input_text_run(label.as<string>(), opt_str(value, v),
                                          flags.value_or(0), ImVec2(0, 0),
                                          hint.as<string>().c_str(), false);
                  });
  // input_text_multiline(label, value?, w, h, flags?) -> changed, text
  ui.set_function("input_text_multiline",
                  [](const sol::object &label, sol::optional<sol::object> value,
                     sol::optional<double> w, sol::optional<double> h,
                     sol::optional<int> flags) {
                    string v;
                    ImVec2 size(static_cast<float>(w.value_or(0)),
                                static_cast<float>(h.value_or(0)));
                    return input_text_run(label.as<string>(), opt_str(value, v),
                                          flags.value_or(0), size, nullptr,
                                          true);
                  });

  // combo(label, current_1based, items_table, popup_max_height?) -> new index
  ui.set_function(
      "combo", [](const sol::object &label, const sol::object &current,
                  const sol::object &items, sol::optional<double> popup_h) {
        if (!ui_ready() || !items.is<sol::table>())
          return obj_int(current);
        auto t = items.as<sol::table>();
        int cur = obj_int(current);
        string preview;
        if (sol::object pv = t[cur]; pv.is<string>())
          preview = pv.as<string>();
        if (popup_h.has_value())
          ImGui::SetNextWindowSizeConstraints(
              ImVec2(0, 0), ImVec2(FLT_MAX, static_cast<float>(*popup_h)));
        if (!ImGui::BeginCombo(label.as<string>().c_str(), preview.c_str()))
          return cur;
        int picked = cur;
        for (int i = 1;; ++i) {
          sol::object it = t[i];
          if (it.get_type() == sol::type::nil)
            break;
          auto s =
              it.is<string>() ? it.as<string>() : std::to_string(obj_num(it));
          if (ImGui::Selectable(s.c_str(), i == cur))
            picked = i;
        }
        ImGui::EndCombo();
        return picked;
      });

  // color_edit4(label, r,g,b,a, flags?) -> {r=,g=,b=,a=}
  ui.set_function(
      "_color_edit4", [&lua](const sol::object &label, const sol::object &r,
                             const sol::object &g, const sol::object &b,
                             const sol::object &a, sol::optional<int> flags) {
        float col[4] = {
            static_cast<float>(obj_num(r)), static_cast<float>(obj_num(g)),
            static_cast<float>(obj_num(b)), static_cast<float>(obj_num(a, 1))};
        bool edited = ui_ready() &&
                      ImGui::ColorEdit4(
                          label.as<string>().c_str(), col,
                          static_cast<ImGuiColorEditFlags>(flags.value_or(0)));
        auto out = lua.create_table();
        out["r"] = to_num(col[0]);
        out["g"] = to_num(col[1]);
        out["b"] = to_num(col[2]);
        out["a"] = to_num(col[3]);
        out["changed"] = edited;
        return out;
      });

  // --- input state
  ui.set_function(
      "is_key_pressed", [](const sol::object &key, sol::optional<bool> repeat) {
        return ui_ready() &&
               ImGui::IsKeyPressed(as_key(key), repeat.value_or(true));
      });
  ui.set_function("is_key_down", [](const sol::object &key) {
    return ui_ready() && ImGui::IsKeyDown(as_key(key));
  });
  ui.set_function("is_key_released", [](const sol::object &key) {
    return ui_ready() && ImGui::IsKeyReleased(as_key(key));
  });
  ui.set_function("is_mouse_clicked", [](sol::optional<int> btn) {
    return ui_ready() && ImGui::IsMouseClicked(
                             static_cast<ImGuiMouseButton>(btn.value_or(0)));
  });
  ui.set_function("is_mouse_down", [](sol::optional<int> btn) {
    return ui_ready() &&
           ImGui::IsMouseDown(static_cast<ImGuiMouseButton>(btn.value_or(0)));
  });
  ui.set_function("is_mouse_released", [](sol::optional<int> btn) {
    return ui_ready() && ImGui::IsMouseReleased(
                             static_cast<ImGuiMouseButton>(btn.value_or(0)));
  });
  ui.set_function("is_mouse_double_clicked", [](sol::optional<int> btn) {
    return ui_ready() && ImGui::IsMouseDoubleClicked(
                             static_cast<ImGuiMouseButton>(btn.value_or(0)));
  });

  ui.set_function("is_item_hovered", [](sol::optional<int> flags) {
    return ui_ready() && ImGui::IsItemHovered(
                             static_cast<ImGuiHoveredFlags>(flags.value_or(0)));
  });
  ui.set_function("is_item_active",
                  [] { return ui_ready() && ImGui::IsItemActive(); });
  ui.set_function("is_item_focused",
                  [] { return ui_ready() && ImGui::IsItemFocused(); });
  ui.set_function("is_item_edited",
                  [] { return ui_ready() && ImGui::IsItemEdited(); });
  ui.set_function("is_item_activated",
                  [] { return ui_ready() && ImGui::IsItemActivated(); });
  ui.set_function("is_item_deactivated",
                  [] { return ui_ready() && ImGui::IsItemDeactivated(); });
  ui.set_function("is_item_visible",
                  [] { return ui_ready() && ImGui::IsItemVisible(); });

  ui.set_function("get_item_rect_min", []() -> std::tuple<double, double> {
    ImVec2 p = ui_ready() ? ImGui::GetItemRectMin() : ImVec2(0, 0);
    return {p.x, p.y};
  });
  ui.set_function("get_item_rect_max", []() -> std::tuple<double, double> {
    ImVec2 p = ui_ready() ? ImGui::GetItemRectMax() : ImVec2(0, 0);
    return {p.x, p.y};
  });
  ui.set_function("get_item_rect_size", []() -> std::tuple<double, double> {
    ImVec2 p = ui_ready() ? ImGui::GetItemRectSize() : ImVec2(0, 0);
    return {p.x, p.y};
  });

  ui.set_function("set_keyboard_focus_here", [](sol::optional<int> offset) {
    // ImGui offset: 0 = next widget (default), -1 = previous widget
    if (ui_ready())
      ImGui::SetKeyboardFocusHere(offset.value_or(0));
  });
  ui.set_function("set_item_default_focus", [] {
    if (ui_ready())
      ImGui::SetItemDefaultFocus();
  });
  ui.set_function("set_next_item_width", [](double w) {
    if (ui_ready())
      ImGui::SetNextItemWidth(static_cast<float>(w));
  });
  ui.set_function("push_text_wrap_pos", [](sol::optional<double> x) {
    if (ui_ready())
      ImGui::PushTextWrapPos(static_cast<float>(x.value_or(0)));
  });
  ui.set_function("pop_text_wrap_pos", [] {
    if (ui_ready())
      ImGui::PopTextWrapPos();
  });

  // --- scrolling
  ui.set_function("get_scroll_x", [] {
    return ui_ready() ? to_num(ImGui::GetScrollX()) : 0.0;
  });
  ui.set_function("get_scroll_y", [] {
    return ui_ready() ? to_num(ImGui::GetScrollY()) : 0.0;
  });
  ui.set_function("get_scroll_max_x", [] {
    return ui_ready() ? to_num(ImGui::GetScrollMaxX()) : 0.0;
  });
  ui.set_function("get_scroll_max_y", [] {
    return ui_ready() ? to_num(ImGui::GetScrollMaxY()) : 0.0;
  });
  ui.set_function("set_scroll_x", [](double v) {
    if (ui_ready())
      ImGui::SetScrollX(static_cast<float>(v));
  });
  ui.set_function("set_scroll_y", [](double v) {
    if (ui_ready())
      ImGui::SetScrollY(static_cast<float>(v));
  });
  ui.set_function("set_scroll_here_x", [](sol::optional<double> ratio) {
    if (ui_ready())
      ImGui::SetScrollHereX(static_cast<float>(ratio.value_or(0.5)));
  });
  ui.set_function("set_scroll_here_y", [](sol::optional<double> ratio) {
    if (ui_ready())
      ImGui::SetScrollHereY(static_cast<float>(ratio.value_or(0.5)));
  });
  ui.set_function(
      "set_scroll_from_pos_x", [](double pos, sol::optional<double> ratio) {
        if (ui_ready())
          ImGui::SetScrollFromPosX(static_cast<float>(pos),
                                   static_cast<float>(ratio.value_or(0.5)));
      });
  ui.set_function(
      "set_scroll_from_pos_y", [](double pos, sol::optional<double> ratio) {
        if (ui_ready())
          ImGui::SetScrollFromPosY(static_cast<float>(pos),
                                   static_cast<float>(ratio.value_or(0.5)));
      });

  // --- cursor / metrics
  ui.set_function("get_cursor_pos", []() -> std::tuple<double, double> {
    ImVec2 p = ui_ready() ? ImGui::GetCursorPos() : ImVec2(0, 0);
    return {p.x, p.y};
  });
  ui.set_function("set_cursor_pos", [](double x, double y) {
    if (ui_ready())
      ImGui::SetCursorPos(ImVec2(static_cast<float>(x), static_cast<float>(y)));
  });
  ui.set_function("get_cursor_screen_pos", []() -> std::tuple<double, double> {
    ImVec2 p = ui_ready() ? ImGui::GetCursorScreenPos() : ImVec2(0, 0);
    return {p.x, p.y};
  });
  ui.set_function("set_cursor_screen_pos", [](double x, double y) {
    if (ui_ready())
      ImGui::SetCursorScreenPos(
          ImVec2(static_cast<float>(x), static_cast<float>(y)));
  });
  ui.set_function(
      "get_content_region_avail", []() -> std::tuple<double, double> {
        ImVec2 p = ui_ready() ? ImGui::GetContentRegionAvail() : ImVec2(0, 0);
        return {p.x, p.y};
      });
  ui.set_function("get_window_pos", []() -> std::tuple<double, double> {
    ImVec2 p = ui_ready() ? ImGui::GetWindowPos() : ImVec2(0, 0);
    return {p.x, p.y};
  });
  ui.set_function("get_window_size", []() -> std::tuple<double, double> {
    ImVec2 p = ui_ready() ? ImGui::GetWindowSize() : ImVec2(0, 0);
    return {p.x, p.y};
  });
  ui.set_function("get_text_line_height", [] {
    return ui_ready() ? to_num(ImGui::GetTextLineHeight()) : 0.0;
  });
  ui.set_function("get_text_line_height_with_spacing", [] {
    return ui_ready() ? to_num(ImGui::GetTextLineHeightWithSpacing()) : 0.0;
  });
  ui.set_function("get_frame_height", [] {
    return ui_ready() ? to_num(ImGui::GetFrameHeight()) : 0.0;
  });
  ui.set_function("get_frame_height_with_spacing", [] {
    return ui_ready() ? to_num(ImGui::GetFrameHeightWithSpacing()) : 0.0;
  });
  ui.set_function("get_font_size", [] {
    return ui_ready() ? to_num(ImGui::GetFontSize()) : 0.0;
  });
  ui.set_function("calc_text_size", [](const sol::object &text,
                                       sol::optional<bool> hide_hash,
                                       sol::optional<double> wrap) {
    ImVec2 p = ui_ready()
                   ? ImGui::CalcTextSize(text.as<string>().c_str(), nullptr,
                                         hide_hash.value_or(true),
                                         static_cast<float>(wrap.value_or(-1)))
                   : ImVec2(0, 0);
    return std::make_tuple(to_num(p.x), to_num(p.y));
  });

  // --- style
  // ui.push_style_color is defined by the Lua wrapper below (accepts a color
  // table or r,g,b,a numbers); it calls this impl
  ui.set_function(
      "_push_style_color",
      [](const sol::object &idx, const sol::object &r, const sol::object &g,
         const sol::object &b, const sol::object &a) {
        // internal: called by the Lua push_style_color wrapper
        if (!ui_ready())
          return;
        ImGui::PushStyleColor(static_cast<ImGuiCol>(obj_int(idx)),
                              ImVec4(static_cast<float>(obj_num(r)),
                                     static_cast<float>(obj_num(g)),
                                     static_cast<float>(obj_num(b)),
                                     static_cast<float>(obj_num(a, 1))));
      });
  ui.set_function("pop_style_color", [](sol::optional<int> count) {
    if (ui_ready())
      ImGui::PopStyleColor(count.value_or(1));
  });
  ui.set_function(
      "push_style_var", [](const sol::object &idx, const sol::object &v) {
        if (!ui_ready())
          return;
        ImGui::PushStyleVar(static_cast<ImGuiStyleVar>(obj_int(idx)),
                            static_cast<float>(obj_num(v)));
      });
  ui.set_function(
      "push_style_var2",
      [](const sol::object &idx, const sol::object &x, const sol::object &y) {
        if (!ui_ready())
          return;
        ImGui::PushStyleVar(static_cast<ImGuiStyleVar>(obj_int(idx)),
                            ImVec2(static_cast<float>(obj_num(x)),
                                   static_cast<float>(obj_num(y))));
      });
  ui.set_function("pop_style_var", [](sol::optional<int> count) {
    if (ui_ready())
      ImGui::PopStyleVar(count.value_or(1));
  });

  // --- columns (legacy)
  ui.set_function("columns", [](sol::optional<int> count,
                                sol::optional<sol::object> id,
                                sol::optional<bool> borders) {
    if (!ui_ready())
      return;
    const string sid_s = id && id->is<string>() ? id->as<string>() : string();
    const char *sid = id && id->is<string>() ? sid_s.c_str() : nullptr;
    ImGui::Columns(count.value_or(1), sid, borders.value_or(true));
  });
  ui.set_function("next_column", [] {
    if (ui_ready())
      ImGui::NextColumn();
  });
  ui.set_function("set_column_width", [](sol::optional<int> col, double width) {
    if (ui_ready())
      ImGui::SetColumnWidth(col.value_or(-1), static_cast<float>(width));
  });
  ui.set_function("get_columns_count",
                  [] { return ui_ready() ? ImGui::GetColumnsCount() : 0; });

  // --- menus / popups / tooltips
  ui.set_function("begin_main_menu_bar",
                  [] { return ui_ready() && ImGui::BeginMainMenuBar(); });
  ui.set_function("end_main_menu_bar", [] {
    if (ui_ready())
      ImGui::EndMainMenuBar();
  });
  ui.set_function("begin_menu", [](const sol::object &label,
                                   sol::optional<bool> enabled) {
    return ui_ready() &&
           ImGui::BeginMenu(label.as<string>().c_str(), enabled.value_or(true));
  });
  ui.set_function("end_menu", [] {
    if (ui_ready())
      ImGui::EndMenu();
  });

  ui.set_function("open_popup", [](const sol::object &id) {
    if (ui_ready())
      ImGui::OpenPopup(id.as<string>().c_str());
  });
  ui.set_function("open_popup_on_item_click",
                  [](const sol::object &id, sol::optional<int> popup_flags) {
                    if (ui_ready())
                      ImGui::OpenPopupOnItemClick(
                          id.as<string>().c_str(),
                          static_cast<ImGuiPopupFlags>(popup_flags.value_or(
                              1))); // 1 = right mouse button
                  });
  ui.set_function("begin_popup", [](const sol::object &id,
                                    sol::optional<int> flags) {
    return ui_ready() &&
           ImGui::BeginPopup(id.as<string>().c_str(),
                             static_cast<ImGuiWindowFlags>(flags.value_or(0)));
  });
  ui.set_function("end_popup", [] {
    if (ui_ready())
      ImGui::EndPopup();
  });
  ui.set_function("close_current_popup", [] {
    if (ui_ready())
      ImGui::CloseCurrentPopup();
  });
  ui.set_function("is_popup_open", [](const sol::object &id,
                                      sol::optional<int> flags) {
    return ui_ready() &&
           ImGui::IsPopupOpen(id.as<string>().c_str(),
                              static_cast<ImGuiPopupFlags>(flags.value_or(0)));
  });

  ui.set_function("begin_tooltip",
                  [] { return ui_ready() && ImGui::BeginTooltip(); });
  ui.set_function("end_tooltip", [] {
    if (ui_ready())
      ImGui::EndTooltip();
  });
  ui.set_function("set_item_tooltip", [](const sol::object &s) {
    if (ui_ready())
      ImGui::SetItemTooltip("%s", s.as<string>().c_str());
  });

  // --- tab bar
  ui.set_function("begin_tab_bar", [](const sol::object &id,
                                      sol::optional<int> flags) {
    return ui_ready() &&
           ImGui::BeginTabBar(id.as<string>().c_str(),
                              static_cast<ImGuiTabBarFlags>(flags.value_or(0)));
  });
  ui.set_function("end_tab_bar", [] {
    if (ui_ready())
      ImGui::EndTabBar();
  });
  ui.set_function("begin_tab_item", [](const sol::object &label,
                                       sol::optional<int> flags) {
    return ui_ready() && ImGui::BeginTabItem(
                             label.as<string>().c_str(), nullptr,
                             static_cast<ImGuiTabItemFlags>(flags.value_or(0)));
  });
  ui.set_function("end_tab_item", [] {
    if (ui_ready())
      ImGui::EndTabItem();
  });

  // --- tables (basic)
  ui.set_function("begin_table", [](const sol::object &id,
                                    const sol::object &columns,
                                    sol::optional<double> outer_w,
                                    sol::optional<double> outer_h,
                                    sol::optional<int> flags) {
    if (!ui_ready())
      return false;
    return ImGui::BeginTable(id.as<string>().c_str(), obj_int(columns),
                             static_cast<ImGuiTableFlags>(flags.value_or(0)),
                             ImVec2(static_cast<float>(outer_w.value_or(0)),
                                    static_cast<float>(outer_h.value_or(0))));
  });
  ui.set_function("end_table", [] {
    if (ui_ready())
      ImGui::EndTable();
  });
  ui.set_function("table_next_row", [](sol::optional<int> flags,
                                       sol::optional<double> min_height) {
    if (ui_ready())
      ImGui::TableNextRow(static_cast<ImGuiTableRowFlags>(flags.value_or(0)),
                          static_cast<float>(min_height.value_or(0)));
  });
  ui.set_function("table_next_column", [] {
    if (ui_ready())
      ImGui::TableNextColumn();
  });
  ui.set_function("table_set_column_index", [](const sol::object &col) {
    if (ui_ready())
      ImGui::TableSetColumnIndex(obj_int(col));
  });
  ui.set_function("table_headers_row", [] {
    if (ui_ready())
      ImGui::TableHeadersRow();
  });

  // --- io / clipboard
  auto io = lua.create_table();
  io.set_function("delta_time", [] {
    return ui_ready() ? to_num(ImGui::GetIO().DeltaTime) : 0.0;
  });
  io.set_function("display_size", []() -> std::tuple<double, double> {
    ImVec2 p = ui_ready() ? ImGui::GetIO().DisplaySize : ImVec2(0, 0);
    return {p.x, p.y};
  });
  io.set_function("mouse_pos", []() -> std::tuple<double, double> {
    ImVec2 p = ui_ready() ? ImGui::GetIO().MousePos : ImVec2(0, 0);
    return {p.x, p.y};
  });
  io.set_function("mouse_delta", []() -> std::tuple<double, double> {
    ImVec2 p = ui_ready() ? ImGui::GetIO().MouseDelta : ImVec2(0, 0);
    return {p.x, p.y};
  });
  io.set_function("want_capture_mouse",
                  [] { return ui_ready() && ImGui::GetIO().WantCaptureMouse; });
  io.set_function("want_capture_keyboard", [] {
    return ui_ready() && ImGui::GetIO().WantCaptureKeyboard;
  });
  io.set_function("want_text_input",
                  [] { return ui_ready() && ImGui::GetIO().WantTextInput; });
  io.set_function("mouse_clicked", [](sol::optional<int> btn) {
    if (!ui_ready())
      return false;
    int b = btn.value_or(0);
    if (b < 0 || b > 4)
      return false;
    return ImGui::GetIO().MouseClicked[b] != 0;
  });
  ui["io"] = io;

  ui.set_function("set_clipboard_text", [](const sol::object &s) {
    if (ui_ready())
      ImGui::SetClipboardText(s.as<string>().c_str());
  });
  ui.set_function("get_clipboard_text", [] {
    return ui_ready()
               ? string(ImGui::GetClipboardText() ? ImGui::GetClipboardText()
                                                  : "")
               : string();
  });

  // --- constant tables
  auto key = lua.create_table();
  for (const auto &[name, k] : key_names())
    key[name] = static_cast<int>(k);
  ui["key"] = key;

  auto col = lua.create_table();
  col["text"] = ImGuiCol_Text;
  col["text_disabled"] = ImGuiCol_TextDisabled;
  col["text_link"] = ImGuiCol_TextLink;
  col["text_selected_bg"] = ImGuiCol_TextSelectedBg;
  col["window_bg"] = ImGuiCol_WindowBg;
  col["child_bg"] = ImGuiCol_ChildBg;
  col["popup_bg"] = ImGuiCol_PopupBg;
  col["border"] = ImGuiCol_Border;
  col["border_shadow"] = ImGuiCol_BorderShadow;
  col["frame_bg"] = ImGuiCol_FrameBg;
  col["frame_bg_hovered"] = ImGuiCol_FrameBgHovered;
  col["frame_bg_active"] = ImGuiCol_FrameBgActive;
  col["title_bg"] = ImGuiCol_TitleBg;
  col["title_bg_active"] = ImGuiCol_TitleBgActive;
  col["title_bg_collapsed"] = ImGuiCol_TitleBgCollapsed;
  col["menu_bar_bg"] = ImGuiCol_MenuBarBg;
  col["scrollbar_bg"] = ImGuiCol_ScrollbarBg;
  col["scrollbar_grab"] = ImGuiCol_ScrollbarGrab;
  col["scrollbar_grab_hovered"] = ImGuiCol_ScrollbarGrabHovered;
  col["scrollbar_grab_active"] = ImGuiCol_ScrollbarGrabActive;
  col["check_mark"] = ImGuiCol_CheckMark;
  col["slider_grab"] = ImGuiCol_SliderGrab;
  col["slider_grab_active"] = ImGuiCol_SliderGrabActive;
  col["button"] = ImGuiCol_Button;
  col["button_hovered"] = ImGuiCol_ButtonHovered;
  col["button_active"] = ImGuiCol_ButtonActive;
  col["header"] = ImGuiCol_Header;
  col["header_hovered"] = ImGuiCol_HeaderHovered;
  col["header_active"] = ImGuiCol_HeaderActive;
  col["separator"] = ImGuiCol_Separator;
  col["separator_hovered"] = ImGuiCol_SeparatorHovered;
  col["separator_active"] = ImGuiCol_SeparatorActive;
  col["resize_grip"] = ImGuiCol_ResizeGrip;
  col["resize_grip_hovered"] = ImGuiCol_ResizeGripHovered;
  col["resize_grip_active"] = ImGuiCol_ResizeGripActive;
  col["tab"] = ImGuiCol_Tab;
  col["tab_hovered"] = ImGuiCol_TabHovered;
  col["tab_active"] = ImGuiCol_TabSelected;
  col["tab_unfocused"] = ImGuiCol_TabDimmed;
  col["tab_unfocused_active"] = ImGuiCol_TabDimmedSelected;
  col["plot_lines"] = ImGuiCol_PlotLines;
  col["plot_lines_hovered"] = ImGuiCol_PlotLinesHovered;
  col["plot_histogram"] = ImGuiCol_PlotHistogram;
  col["plot_histogram_hovered"] = ImGuiCol_PlotHistogramHovered;
  col["table_header_bg"] = ImGuiCol_TableHeaderBg;
  col["table_border_strong"] = ImGuiCol_TableBorderStrong;
  col["table_border_light"] = ImGuiCol_TableBorderLight;
  col["table_row_bg"] = ImGuiCol_TableRowBg;
  col["table_row_bg_alt"] = ImGuiCol_TableRowBgAlt;
  col["drag_drop_target"] = ImGuiCol_DragDropTarget;
  col["nav_cursor"] = ImGuiCol_NavCursor;
  col["nav_windowing_dim_bg"] = ImGuiCol_NavWindowingDimBg;
  col["nav_windowing_highlight"] = ImGuiCol_NavWindowingHighlight;
  col["modal_window_dim_bg"] = ImGuiCol_ModalWindowDimBg;
  col["dock_space_bg"] = ImGuiCol_DockingEmptyBg;
  col["dock_space_preview"] = ImGuiCol_DockingPreview;
  col["input_text_cursor"] = ImGuiCol_InputTextCursor;
  col["tab_selected"] = ImGuiCol_TabSelected;
  col["tab_selected_overline"] = ImGuiCol_TabSelectedOverline;
  col["tab_dimmed"] = ImGuiCol_TabDimmed;
  col["tab_dimmed_selected"] = ImGuiCol_TabDimmedSelected;
  col["tab_dimmed_selected_overline"] = ImGuiCol_TabDimmedSelectedOverline;
  col["docking_preview"] = ImGuiCol_DockingPreview;
  col["docking_empty_bg"] = ImGuiCol_DockingEmptyBg;
  col["tree_lines"] = ImGuiCol_TreeLines;
  col["count"] = ImGuiCol_COUNT;
  col["nav_highlight"] = ImGuiCol_NavHighlight;
  ui["col"] = col;

  auto sv = lua.create_table();
  sv["alpha"] = ImGuiStyleVar_Alpha;
  sv["disabled_alpha"] = ImGuiStyleVar_DisabledAlpha;
  sv["window_padding"] = ImGuiStyleVar_WindowPadding;
  sv["window_rounding"] = ImGuiStyleVar_WindowRounding;
  sv["window_border_size"] = ImGuiStyleVar_WindowBorderSize;
  sv["window_min_size"] = ImGuiStyleVar_WindowMinSize;
  sv["window_title_align"] = ImGuiStyleVar_WindowTitleAlign;
  sv["child_rounding"] = ImGuiStyleVar_ChildRounding;
  sv["child_border_size"] = ImGuiStyleVar_ChildBorderSize;
  sv["popup_rounding"] = ImGuiStyleVar_PopupRounding;
  sv["popup_border_size"] = ImGuiStyleVar_PopupBorderSize;
  sv["frame_padding"] = ImGuiStyleVar_FramePadding;
  sv["frame_rounding"] = ImGuiStyleVar_FrameRounding;
  sv["frame_border_size"] = ImGuiStyleVar_FrameBorderSize;
  sv["item_spacing"] = ImGuiStyleVar_ItemSpacing;
  sv["item_inner_spacing"] = ImGuiStyleVar_ItemInnerSpacing;
  sv["cell_padding"] = ImGuiStyleVar_CellPadding;
  sv["indent_spacing"] = ImGuiStyleVar_IndentSpacing;
  sv["scrollbar_size"] = ImGuiStyleVar_ScrollbarSize;
  sv["scrollbar_rounding"] = ImGuiStyleVar_ScrollbarRounding;
  sv["scrollbar_padding"] = ImGuiStyleVar_ScrollbarPadding;
  sv["grab_min_size"] = ImGuiStyleVar_GrabMinSize;
  sv["grab_rounding"] = ImGuiStyleVar_GrabRounding;
  sv["button_text_align"] = ImGuiStyleVar_ButtonTextAlign;
  sv["selectable_text_align"] = ImGuiStyleVar_SelectableTextAlign;
  sv["separator_text_border_size"] = ImGuiStyleVar_SeparatorTextBorderSize;
  sv["separator_text_align"] = ImGuiStyleVar_SeparatorTextAlign;
  sv["separator_text_padding"] = ImGuiStyleVar_SeparatorTextPadding;
  sv["dock_space_separator_size"] = ImGuiStyleVar_DockingSeparatorSize;
  sv["tab_bar_border_size"] = ImGuiStyleVar_TabBarBorderSize;
  sv["tab_bar_overline_size"] = ImGuiStyleVar_TabBarOverlineSize;
  sv["tab_border_size"] = ImGuiStyleVar_TabBorderSize;
  sv["tab_min_width_base"] = ImGuiStyleVar_TabMinWidthBase;
  sv["tab_min_width_shrink"] = ImGuiStyleVar_TabMinWidthShrink;
  sv["tab_rounding"] = ImGuiStyleVar_TabRounding;
  sv["tree_lines_size"] = ImGuiStyleVar_TreeLinesSize;
  sv["tree_lines_rounding"] = ImGuiStyleVar_TreeLinesRounding;
  sv["image_border_size"] = ImGuiStyleVar_ImageBorderSize;
  sv["table_angled_headers_angle"] = ImGuiStyleVar_TableAngledHeadersAngle;
  sv["table_angled_headers_text_align"] =
      ImGuiStyleVar_TableAngledHeadersTextAlign;
  sv["docking_separator_size"] = ImGuiStyleVar_DockingSeparatorSize;
  ui["style_var"] = sv;

  auto wf = lua.create_table();
  wf["none"] = ImGuiWindowFlags_None;
  wf["no_title_bar"] = ImGuiWindowFlags_NoTitleBar;
  wf["no_resize"] = ImGuiWindowFlags_NoResize;
  wf["no_move"] = ImGuiWindowFlags_NoMove;
  wf["no_scrollbar"] = ImGuiWindowFlags_NoScrollbar;
  wf["no_scroll_with_mouse"] = ImGuiWindowFlags_NoScrollWithMouse;
  wf["no_collapse"] = ImGuiWindowFlags_NoCollapse;
  wf["always_auto_resize"] = ImGuiWindowFlags_AlwaysAutoResize;
  wf["no_background"] = ImGuiWindowFlags_NoBackground;
  wf["no_saved_settings"] = ImGuiWindowFlags_NoSavedSettings;
  wf["no_inputs"] = ImGuiWindowFlags_NoInputs;
  wf["no_focus_on_appearing"] = ImGuiWindowFlags_NoFocusOnAppearing;
  wf["no_bring_to_front_on_focus"] = ImGuiWindowFlags_NoBringToFrontOnFocus;
  wf["always_vertical_scrollbar"] = ImGuiWindowFlags_AlwaysVerticalScrollbar;
  wf["always_horizontal_scrollbar"] =
      ImGuiWindowFlags_AlwaysHorizontalScrollbar;
  wf["no_nav"] = ImGuiWindowFlags_NoNav;
  wf["no_decoration"] = ImGuiWindowFlags_NoDecoration;
  wf["no_docking"] = ImGuiWindowFlags_NoDocking;
  wf["unsaved_document"] = ImGuiWindowFlags_UnsavedDocument;
  wf["tooltip"] = ImGuiWindowFlags_Tooltip;
  wf["popup"] = ImGuiWindowFlags_Popup;
  wf["modal"] = ImGuiWindowFlags_Modal;
  wf["no_mouse_inputs"] = ImGuiWindowFlags_NoMouseInputs;
  wf["menu_bar"] = ImGuiWindowFlags_MenuBar;
  wf["horizontal_scrollbar"] = ImGuiWindowFlags_HorizontalScrollbar;
  wf["no_nav_inputs"] = ImGuiWindowFlags_NoNavInputs;
  wf["no_nav_focus"] = ImGuiWindowFlags_NoNavFocus;
  wf["dock_node_host"] = ImGuiWindowFlags_DockNodeHost;
  wf["child_window"] = ImGuiWindowFlags_ChildWindow;
  wf["child_menu"] = ImGuiWindowFlags_ChildMenu;
  wf["nav_flattened"] = ImGuiWindowFlags_NavFlattened;
  wf["always_use_window_padding"] = ImGuiWindowFlags_AlwaysUseWindowPadding;
  ui["window_flags"] = wf;

  auto cf = lua.create_table();
  cf["none"] = ImGuiChildFlags_None;
  cf["border"] = ImGuiChildFlags_Border;
  cf["borders"] = ImGuiChildFlags_Borders;
  cf["always_use_window_padding"] = ImGuiChildFlags_AlwaysUseWindowPadding;
  cf["resize_x"] = ImGuiChildFlags_ResizeX;
  cf["resize_y"] = ImGuiChildFlags_ResizeY;
  cf["auto_resize_x"] = ImGuiChildFlags_AutoResizeX;
  cf["auto_resize_y"] = ImGuiChildFlags_AutoResizeY;
  cf["always_auto_resize"] = ImGuiChildFlags_AlwaysAutoResize;
  cf["frame_style"] = ImGuiChildFlags_FrameStyle;
  cf["nav_flattened"] = ImGuiChildFlags_NavFlattened;
  ui["child_flags"] = cf;

  auto itf = lua.create_table();
  itf["chars_decimal"] = ImGuiInputTextFlags_CharsDecimal;
  itf["chars_hexadecimal"] = ImGuiInputTextFlags_CharsHexadecimal;
  itf["chars_uppercase"] = ImGuiInputTextFlags_CharsUppercase;
  itf["chars_no_blank"] = ImGuiInputTextFlags_CharsNoBlank;
  itf["auto_select_all"] = ImGuiInputTextFlags_AutoSelectAll;
  itf["enter_returns_true"] = ImGuiInputTextFlags_EnterReturnsTrue;
  itf["password"] = ImGuiInputTextFlags_Password;
  itf["allow_tab_input"] = ImGuiInputTextFlags_AllowTabInput;
  itf["ctrl_enter_for_new_line"] = ImGuiInputTextFlags_CtrlEnterForNewLine;
  itf["no_horizontal_scroll"] = ImGuiInputTextFlags_NoHorizontalScroll;
  itf["chars_scientific"] = ImGuiInputTextFlags_CharsScientific;
  itf["always_overwrite"] = ImGuiInputTextFlags_AlwaysOverwrite;
  itf["word_wrap"] = ImGuiInputTextFlags_WordWrap;
  itf["read_only"] = ImGuiInputTextFlags_ReadOnly;
  itf["escape_clears_all"] = ImGuiInputTextFlags_EscapeClearsAll;
  itf["callback_completion"] = ImGuiInputTextFlags_CallbackCompletion;
  itf["callback_history"] = ImGuiInputTextFlags_CallbackHistory;
  itf["callback_always"] = ImGuiInputTextFlags_CallbackAlways;
  itf["callback_char_filter"] = ImGuiInputTextFlags_CallbackCharFilter;
  itf["callback_edit"] = ImGuiInputTextFlags_CallbackEdit;
  itf["none"] = ImGuiInputTextFlags_None;
  itf["parse_empty_ref_val"] = ImGuiInputTextFlags_ParseEmptyRefVal;
  itf["display_empty_ref_val"] = ImGuiInputTextFlags_DisplayEmptyRefVal;
  itf["no_undo_redo"] = ImGuiInputTextFlags_NoUndoRedo;
  itf["elide_left"] = ImGuiInputTextFlags_ElideLeft;
  itf["callback_resize"] = ImGuiInputTextFlags_CallbackResize;
  ui["input_text_flags"] = itf;

  auto cond = lua.create_table();
  cond["none"] = ImGuiCond_None;
  cond["always"] = ImGuiCond_Always;
  cond["once"] = ImGuiCond_Once;
  cond["first_use_ever"] = ImGuiCond_FirstUseEver;
  cond["appearing"] = ImGuiCond_Appearing;
  ui["cond"] = cond;

  auto dir = lua.create_table();
  dir["none"] = ImGuiDir_None;
  dir["left"] = ImGuiDir_Left;
  dir["right"] = ImGuiDir_Right;
  dir["up"] = ImGuiDir_Up;
  dir["down"] = ImGuiDir_Down;
  ui["dir"] = dir;

  auto tnf = lua.create_table();
  tnf["leaf"] = ImGuiTreeNodeFlags_Leaf;
  tnf["framed"] = ImGuiTreeNodeFlags_Framed;
  tnf["allow_item_overlap"] = ImGuiTreeNodeFlags_AllowItemOverlap;
  tnf["no_tree_push_on_open"] = ImGuiTreeNodeFlags_NoTreePushOnOpen;
  tnf["no_auto_open_on_log"] = ImGuiTreeNodeFlags_NoAutoOpenOnLog;
  tnf["default_open"] = ImGuiTreeNodeFlags_DefaultOpen;
  tnf["open_on_double_click"] = ImGuiTreeNodeFlags_OpenOnDoubleClick;
  tnf["open_on_arrow"] = ImGuiTreeNodeFlags_OpenOnArrow;
  tnf["leaf_flag"] = ImGuiTreeNodeFlags_Leaf;
  tnf["none"] = ImGuiTreeNodeFlags_None;
  tnf["selected"] = ImGuiTreeNodeFlags_Selected;
  tnf["allow_overlap"] = ImGuiTreeNodeFlags_AllowOverlap;
  tnf["bullet"] = ImGuiTreeNodeFlags_Bullet;
  tnf["frame_padding"] = ImGuiTreeNodeFlags_FramePadding;
  tnf["span_avail_width"] = ImGuiTreeNodeFlags_SpanAvailWidth;
  tnf["span_full_width"] = ImGuiTreeNodeFlags_SpanFullWidth;
  tnf["span_label_width"] = ImGuiTreeNodeFlags_SpanLabelWidth;
  tnf["span_all_columns"] = ImGuiTreeNodeFlags_SpanAllColumns;
  tnf["label_span_all_columns"] = ImGuiTreeNodeFlags_LabelSpanAllColumns;
  tnf["nav_left_jumps_to_parent"] = ImGuiTreeNodeFlags_NavLeftJumpsToParent;
  tnf["collapsing_header"] = ImGuiTreeNodeFlags_CollapsingHeader;
  tnf["draw_lines_none"] = ImGuiTreeNodeFlags_DrawLinesNone;
  tnf["draw_lines_full"] = ImGuiTreeNodeFlags_DrawLinesFull;
  tnf["draw_lines_to_nodes"] = ImGuiTreeNodeFlags_DrawLinesToNodes;
  tnf["nav_left_jumps_back_here"] = ImGuiTreeNodeFlags_NavLeftJumpsBackHere;
  tnf["span_text_width"] = ImGuiTreeNodeFlags_SpanTextWidth;
  ui["tree_node_flags"] = tnf;

  auto item_flags = lua.create_table();
  item_flags["none"] = ImGuiItemFlags_None;
  item_flags["no_tab_stop"] = ImGuiItemFlags_NoTabStop;
  item_flags["no_nav"] = ImGuiItemFlags_NoNav;
  item_flags["no_nav_default_focus"] = ImGuiItemFlags_NoNavDefaultFocus;
  item_flags["button_repeat"] = ImGuiItemFlags_ButtonRepeat;
  item_flags["auto_close_popups"] = ImGuiItemFlags_AutoClosePopups;
  item_flags["allow_duplicate_id"] = ImGuiItemFlags_AllowDuplicateId;
  ui["item_flags"] = item_flags;

  auto popup_flags = lua.create_table();
  popup_flags["none"] = ImGuiPopupFlags_None;
  popup_flags["mouse_button_left"] = ImGuiPopupFlags_MouseButtonLeft;
  popup_flags["mouse_button_right"] = ImGuiPopupFlags_MouseButtonRight;
  popup_flags["mouse_button_middle"] = ImGuiPopupFlags_MouseButtonMiddle;
  popup_flags["mouse_button_mask"] = ImGuiPopupFlags_MouseButtonMask_;
  popup_flags["mouse_button_default"] = ImGuiPopupFlags_MouseButtonDefault_;
  popup_flags["no_reopen"] = ImGuiPopupFlags_NoReopen;
  popup_flags["no_open_over_existing_popup"] =
      ImGuiPopupFlags_NoOpenOverExistingPopup;
  popup_flags["no_open_over_items"] = ImGuiPopupFlags_NoOpenOverItems;
  popup_flags["any_popup_id"] = ImGuiPopupFlags_AnyPopupId;
  popup_flags["any_popup_level"] = ImGuiPopupFlags_AnyPopupLevel;
  popup_flags["any_popup"] = ImGuiPopupFlags_AnyPopup;
  ui["popup_flags"] = popup_flags;

  auto selectable_flags = lua.create_table();
  selectable_flags["none"] = ImGuiSelectableFlags_None;
  selectable_flags["no_auto_close_popups"] =
      ImGuiSelectableFlags_NoAutoClosePopups;
  selectable_flags["span_all_columns"] = ImGuiSelectableFlags_SpanAllColumns;
  selectable_flags["allow_double_click"] =
      ImGuiSelectableFlags_AllowDoubleClick;
  selectable_flags["disabled"] = ImGuiSelectableFlags_Disabled;
  selectable_flags["allow_overlap"] = ImGuiSelectableFlags_AllowOverlap;
  selectable_flags["highlight"] = ImGuiSelectableFlags_Highlight;
  selectable_flags["select_on_nav"] = ImGuiSelectableFlags_SelectOnNav;
  selectable_flags["dont_close_popups"] = ImGuiSelectableFlags_DontClosePopups;
  selectable_flags["allow_item_overlap"] =
      ImGuiSelectableFlags_AllowItemOverlap;
  ui["selectable_flags"] = selectable_flags;

  auto combo_flags = lua.create_table();
  combo_flags["none"] = ImGuiComboFlags_None;
  combo_flags["popup_align_left"] = ImGuiComboFlags_PopupAlignLeft;
  combo_flags["height_small"] = ImGuiComboFlags_HeightSmall;
  combo_flags["height_regular"] = ImGuiComboFlags_HeightRegular;
  combo_flags["height_large"] = ImGuiComboFlags_HeightLarge;
  combo_flags["height_largest"] = ImGuiComboFlags_HeightLargest;
  combo_flags["no_arrow_button"] = ImGuiComboFlags_NoArrowButton;
  combo_flags["no_preview"] = ImGuiComboFlags_NoPreview;
  combo_flags["width_fit_preview"] = ImGuiComboFlags_WidthFitPreview;
  combo_flags["height_mask"] = ImGuiComboFlags_HeightMask_;
  ui["combo_flags"] = combo_flags;

  auto tab_bar_flags = lua.create_table();
  tab_bar_flags["none"] = ImGuiTabBarFlags_None;
  tab_bar_flags["reorderable"] = ImGuiTabBarFlags_Reorderable;
  tab_bar_flags["auto_select_new_tabs"] = ImGuiTabBarFlags_AutoSelectNewTabs;
  tab_bar_flags["tab_list_popup_button"] = ImGuiTabBarFlags_TabListPopupButton;
  tab_bar_flags["no_close_with_middle_mouse_button"] =
      ImGuiTabBarFlags_NoCloseWithMiddleMouseButton;
  tab_bar_flags["no_tab_list_scrolling_buttons"] =
      ImGuiTabBarFlags_NoTabListScrollingButtons;
  tab_bar_flags["no_tooltip"] = ImGuiTabBarFlags_NoTooltip;
  tab_bar_flags["draw_selected_overline"] =
      ImGuiTabBarFlags_DrawSelectedOverline;
  tab_bar_flags["fitting_policy_mixed"] = ImGuiTabBarFlags_FittingPolicyMixed;
  tab_bar_flags["fitting_policy_shrink"] = ImGuiTabBarFlags_FittingPolicyShrink;
  tab_bar_flags["fitting_policy_scroll"] = ImGuiTabBarFlags_FittingPolicyScroll;
  tab_bar_flags["fitting_policy_mask"] = ImGuiTabBarFlags_FittingPolicyMask_;
  tab_bar_flags["fitting_policy_default"] =
      ImGuiTabBarFlags_FittingPolicyDefault_;
  tab_bar_flags["fitting_policy_resize_down"] =
      ImGuiTabBarFlags_FittingPolicyResizeDown;
  ui["tab_bar_flags"] = tab_bar_flags;

  auto tab_item_flags = lua.create_table();
  tab_item_flags["none"] = ImGuiTabItemFlags_None;
  tab_item_flags["unsaved_document"] = ImGuiTabItemFlags_UnsavedDocument;
  tab_item_flags["set_selected"] = ImGuiTabItemFlags_SetSelected;
  tab_item_flags["no_close_with_middle_mouse_button"] =
      ImGuiTabItemFlags_NoCloseWithMiddleMouseButton;
  tab_item_flags["no_push_id"] = ImGuiTabItemFlags_NoPushId;
  tab_item_flags["no_tooltip"] = ImGuiTabItemFlags_NoTooltip;
  tab_item_flags["no_reorder"] = ImGuiTabItemFlags_NoReorder;
  tab_item_flags["leading"] = ImGuiTabItemFlags_Leading;
  tab_item_flags["trailing"] = ImGuiTabItemFlags_Trailing;
  tab_item_flags["no_assumed_closure"] = ImGuiTabItemFlags_NoAssumedClosure;
  ui["tab_item_flags"] = tab_item_flags;

  auto focused_flags = lua.create_table();
  focused_flags["none"] = ImGuiFocusedFlags_None;
  focused_flags["child_windows"] = ImGuiFocusedFlags_ChildWindows;
  focused_flags["root_window"] = ImGuiFocusedFlags_RootWindow;
  focused_flags["any_window"] = ImGuiFocusedFlags_AnyWindow;
  focused_flags["no_popup_hierarchy"] = ImGuiFocusedFlags_NoPopupHierarchy;
  focused_flags["dock_hierarchy"] = ImGuiFocusedFlags_DockHierarchy;
  focused_flags["root_and_child_windows"] =
      ImGuiFocusedFlags_RootAndChildWindows;
  ui["focused_flags"] = focused_flags;

  auto hovered_flags = lua.create_table();
  hovered_flags["none"] = ImGuiHoveredFlags_None;
  hovered_flags["child_windows"] = ImGuiHoveredFlags_ChildWindows;
  hovered_flags["root_window"] = ImGuiHoveredFlags_RootWindow;
  hovered_flags["any_window"] = ImGuiHoveredFlags_AnyWindow;
  hovered_flags["no_popup_hierarchy"] = ImGuiHoveredFlags_NoPopupHierarchy;
  hovered_flags["dock_hierarchy"] = ImGuiHoveredFlags_DockHierarchy;
  hovered_flags["allow_when_blocked_by_popup"] =
      ImGuiHoveredFlags_AllowWhenBlockedByPopup;
  hovered_flags["allow_when_blocked_by_active_item"] =
      ImGuiHoveredFlags_AllowWhenBlockedByActiveItem;
  hovered_flags["allow_when_overlapped_by_item"] =
      ImGuiHoveredFlags_AllowWhenOverlappedByItem;
  hovered_flags["allow_when_overlapped_by_window"] =
      ImGuiHoveredFlags_AllowWhenOverlappedByWindow;
  hovered_flags["allow_when_disabled"] = ImGuiHoveredFlags_AllowWhenDisabled;
  hovered_flags["no_nav_override"] = ImGuiHoveredFlags_NoNavOverride;
  hovered_flags["allow_when_overlapped"] =
      ImGuiHoveredFlags_AllowWhenOverlapped;
  hovered_flags["rect_only"] = ImGuiHoveredFlags_RectOnly;
  hovered_flags["root_and_child_windows"] =
      ImGuiHoveredFlags_RootAndChildWindows;
  hovered_flags["for_tooltip"] = ImGuiHoveredFlags_ForTooltip;
  hovered_flags["stationary"] = ImGuiHoveredFlags_Stationary;
  hovered_flags["delay_none"] = ImGuiHoveredFlags_DelayNone;
  hovered_flags["delay_short"] = ImGuiHoveredFlags_DelayShort;
  hovered_flags["delay_normal"] = ImGuiHoveredFlags_DelayNormal;
  hovered_flags["no_shared_delay"] = ImGuiHoveredFlags_NoSharedDelay;
  ui["hovered_flags"] = hovered_flags;

  auto dock_node_flags = lua.create_table();
  dock_node_flags["none"] = ImGuiDockNodeFlags_None;
  dock_node_flags["keep_alive_only"] = ImGuiDockNodeFlags_KeepAliveOnly;
  dock_node_flags["no_docking_over_central_node"] =
      ImGuiDockNodeFlags_NoDockingOverCentralNode;
  dock_node_flags["passthru_central_node"] =
      ImGuiDockNodeFlags_PassthruCentralNode;
  dock_node_flags["no_docking_split"] = ImGuiDockNodeFlags_NoDockingSplit;
  dock_node_flags["no_resize"] = ImGuiDockNodeFlags_NoResize;
  dock_node_flags["auto_hide_tab_bar"] = ImGuiDockNodeFlags_AutoHideTabBar;
  dock_node_flags["no_undocking"] = ImGuiDockNodeFlags_NoUndocking;
  dock_node_flags["no_split"] = ImGuiDockNodeFlags_NoSplit;
  dock_node_flags["no_docking_in_central_node"] =
      ImGuiDockNodeFlags_NoDockingInCentralNode;
  ui["dock_node_flags"] = dock_node_flags;

  auto drag_drop_flags = lua.create_table();
  drag_drop_flags["none"] = ImGuiDragDropFlags_None;
  drag_drop_flags["source_no_preview_tooltip"] =
      ImGuiDragDropFlags_SourceNoPreviewTooltip;
  drag_drop_flags["source_no_disable_hover"] =
      ImGuiDragDropFlags_SourceNoDisableHover;
  drag_drop_flags["source_no_hold_to_open_others"] =
      ImGuiDragDropFlags_SourceNoHoldToOpenOthers;
  drag_drop_flags["source_allow_null_id"] =
      ImGuiDragDropFlags_SourceAllowNullID;
  drag_drop_flags["source_extern"] = ImGuiDragDropFlags_SourceExtern;
  drag_drop_flags["payload_auto_expire"] = ImGuiDragDropFlags_PayloadAutoExpire;
  drag_drop_flags["payload_no_cross_context"] =
      ImGuiDragDropFlags_PayloadNoCrossContext;
  drag_drop_flags["payload_no_cross_process"] =
      ImGuiDragDropFlags_PayloadNoCrossProcess;
  drag_drop_flags["accept_before_delivery"] =
      ImGuiDragDropFlags_AcceptBeforeDelivery;
  drag_drop_flags["accept_no_draw_default_rect"] =
      ImGuiDragDropFlags_AcceptNoDrawDefaultRect;
  drag_drop_flags["accept_no_preview_tooltip"] =
      ImGuiDragDropFlags_AcceptNoPreviewTooltip;
  drag_drop_flags["accept_peek_only"] = ImGuiDragDropFlags_AcceptPeekOnly;
  drag_drop_flags["source_auto_expire_payload"] =
      ImGuiDragDropFlags_SourceAutoExpirePayload;
  ui["drag_drop_flags"] = drag_drop_flags;

  auto data_type = lua.create_table();
  data_type["s8"] = ImGuiDataType_S8;
  data_type["u8"] = ImGuiDataType_U8;
  data_type["s16"] = ImGuiDataType_S16;
  data_type["u16"] = ImGuiDataType_U16;
  data_type["s32"] = ImGuiDataType_S32;
  data_type["u32"] = ImGuiDataType_U32;
  data_type["s64"] = ImGuiDataType_S64;
  data_type["u64"] = ImGuiDataType_U64;
  data_type["float"] = ImGuiDataType_Float;
  data_type["double"] = ImGuiDataType_Double;
  data_type["bool"] = ImGuiDataType_Bool;
  data_type["string"] = ImGuiDataType_String;
  ui["data_type"] = data_type;

  auto sort_direction = lua.create_table();
  sort_direction["none"] = ImGuiSortDirection_None;
  sort_direction["ascending"] = ImGuiSortDirection_Ascending;
  sort_direction["descending"] = ImGuiSortDirection_Descending;
  ui["sort_direction"] = sort_direction;

  auto input_flags = lua.create_table();
  input_flags["none"] = ImGuiInputFlags_None;
  input_flags["repeat"] = ImGuiInputFlags_Repeat;
  input_flags["route_active"] = ImGuiInputFlags_RouteActive;
  input_flags["route_focused"] = ImGuiInputFlags_RouteFocused;
  input_flags["route_global"] = ImGuiInputFlags_RouteGlobal;
  input_flags["route_always"] = ImGuiInputFlags_RouteAlways;
  input_flags["route_over_focused"] = ImGuiInputFlags_RouteOverFocused;
  input_flags["route_over_active"] = ImGuiInputFlags_RouteOverActive;
  input_flags["route_unless_bg_focused"] = ImGuiInputFlags_RouteUnlessBgFocused;
  input_flags["route_from_root_window"] = ImGuiInputFlags_RouteFromRootWindow;
  input_flags["tooltip"] = ImGuiInputFlags_Tooltip;
  ui["input_flags"] = input_flags;

  auto config_flags = lua.create_table();
  config_flags["none"] = ImGuiConfigFlags_None;
  config_flags["nav_enable_keyboard"] = ImGuiConfigFlags_NavEnableKeyboard;
  config_flags["nav_enable_gamepad"] = ImGuiConfigFlags_NavEnableGamepad;
  config_flags["no_mouse"] = ImGuiConfigFlags_NoMouse;
  config_flags["no_mouse_cursor_change"] = ImGuiConfigFlags_NoMouseCursorChange;
  config_flags["no_keyboard"] = ImGuiConfigFlags_NoKeyboard;
  config_flags["docking_enable"] = ImGuiConfigFlags_DockingEnable;
  config_flags["viewports_enable"] = ImGuiConfigFlags_ViewportsEnable;
  config_flags["is_srgb"] = ImGuiConfigFlags_IsSRGB;
  config_flags["is_touch_screen"] = ImGuiConfigFlags_IsTouchScreen;
  config_flags["nav_enable_set_mouse_pos"] =
      ImGuiConfigFlags_NavEnableSetMousePos;
  config_flags["nav_no_capture_keyboard"] =
      ImGuiConfigFlags_NavNoCaptureKeyboard;
  config_flags["dpi_enable_scale_fonts"] = ImGuiConfigFlags_DpiEnableScaleFonts;
  config_flags["dpi_enable_scale_viewports"] =
      ImGuiConfigFlags_DpiEnableScaleViewports;
  ui["config_flags"] = config_flags;

  auto backend_flags = lua.create_table();
  backend_flags["none"] = ImGuiBackendFlags_None;
  backend_flags["has_gamepad"] = ImGuiBackendFlags_HasGamepad;
  backend_flags["has_mouse_cursors"] = ImGuiBackendFlags_HasMouseCursors;
  backend_flags["has_set_mouse_pos"] = ImGuiBackendFlags_HasSetMousePos;
  backend_flags["renderer_has_vtx_offset"] =
      ImGuiBackendFlags_RendererHasVtxOffset;
  backend_flags["renderer_has_textures"] =
      ImGuiBackendFlags_RendererHasTextures;
  backend_flags["platform_has_viewports"] =
      ImGuiBackendFlags_PlatformHasViewports;
  backend_flags["has_mouse_hovered_viewport"] =
      ImGuiBackendFlags_HasMouseHoveredViewport;
  backend_flags["renderer_has_viewports"] =
      ImGuiBackendFlags_RendererHasViewports;
  ui["backend_flags"] = backend_flags;

  auto button_flags = lua.create_table();
  button_flags["none"] = ImGuiButtonFlags_None;
  button_flags["mouse_button_left"] = ImGuiButtonFlags_MouseButtonLeft;
  button_flags["mouse_button_right"] = ImGuiButtonFlags_MouseButtonRight;
  button_flags["mouse_button_middle"] = ImGuiButtonFlags_MouseButtonMiddle;
  button_flags["mouse_button_mask"] = ImGuiButtonFlags_MouseButtonMask_;
  button_flags["enable_nav"] = ImGuiButtonFlags_EnableNav;
  ui["button_flags"] = button_flags;

  auto color_edit_flags = lua.create_table();
  color_edit_flags["none"] = ImGuiColorEditFlags_None;
  color_edit_flags["no_alpha"] = ImGuiColorEditFlags_NoAlpha;
  color_edit_flags["no_picker"] = ImGuiColorEditFlags_NoPicker;
  color_edit_flags["no_options"] = ImGuiColorEditFlags_NoOptions;
  color_edit_flags["no_small_preview"] = ImGuiColorEditFlags_NoSmallPreview;
  color_edit_flags["no_inputs"] = ImGuiColorEditFlags_NoInputs;
  color_edit_flags["no_tooltip"] = ImGuiColorEditFlags_NoTooltip;
  color_edit_flags["no_label"] = ImGuiColorEditFlags_NoLabel;
  color_edit_flags["no_side_preview"] = ImGuiColorEditFlags_NoSidePreview;
  color_edit_flags["no_drag_drop"] = ImGuiColorEditFlags_NoDragDrop;
  color_edit_flags["no_border"] = ImGuiColorEditFlags_NoBorder;
  color_edit_flags["alpha_opaque"] = ImGuiColorEditFlags_AlphaOpaque;
  color_edit_flags["alpha_no_bg"] = ImGuiColorEditFlags_AlphaNoBg;
  color_edit_flags["alpha_preview_half"] = ImGuiColorEditFlags_AlphaPreviewHalf;
  color_edit_flags["alpha_bar"] = ImGuiColorEditFlags_AlphaBar;
  color_edit_flags["hdr"] = ImGuiColorEditFlags_HDR;
  color_edit_flags["display_rgb"] = ImGuiColorEditFlags_DisplayRGB;
  color_edit_flags["display_hsv"] = ImGuiColorEditFlags_DisplayHSV;
  color_edit_flags["display_hex"] = ImGuiColorEditFlags_DisplayHex;
  color_edit_flags["uint8"] = ImGuiColorEditFlags_Uint8;
  color_edit_flags["float"] = ImGuiColorEditFlags_Float;
  color_edit_flags["picker_hue_bar"] = ImGuiColorEditFlags_PickerHueBar;
  color_edit_flags["picker_hue_wheel"] = ImGuiColorEditFlags_PickerHueWheel;
  color_edit_flags["input_rgb"] = ImGuiColorEditFlags_InputRGB;
  color_edit_flags["input_hsv"] = ImGuiColorEditFlags_InputHSV;
  color_edit_flags["default_options"] = ImGuiColorEditFlags_DefaultOptions_;
  color_edit_flags["alpha_mask"] = ImGuiColorEditFlags_AlphaMask_;
  color_edit_flags["display_mask"] = ImGuiColorEditFlags_DisplayMask_;
  color_edit_flags["data_type_mask"] = ImGuiColorEditFlags_DataTypeMask_;
  color_edit_flags["picker_mask"] = ImGuiColorEditFlags_PickerMask_;
  color_edit_flags["input_mask"] = ImGuiColorEditFlags_InputMask_;
  color_edit_flags["alpha_preview"] = ImGuiColorEditFlags_AlphaPreview;
  ui["color_edit_flags"] = color_edit_flags;

  auto slider_flags = lua.create_table();
  slider_flags["none"] = ImGuiSliderFlags_None;
  slider_flags["logarithmic"] = ImGuiSliderFlags_Logarithmic;
  slider_flags["no_round_to_format"] = ImGuiSliderFlags_NoRoundToFormat;
  slider_flags["no_input"] = ImGuiSliderFlags_NoInput;
  slider_flags["wrap_around"] = ImGuiSliderFlags_WrapAround;
  slider_flags["clamp_on_input"] = ImGuiSliderFlags_ClampOnInput;
  slider_flags["clamp_zero_range"] = ImGuiSliderFlags_ClampZeroRange;
  slider_flags["no_speed_tweaks"] = ImGuiSliderFlags_NoSpeedTweaks;
  slider_flags["always_clamp"] = ImGuiSliderFlags_AlwaysClamp;
  slider_flags["invalid_mask"] = ImGuiSliderFlags_InvalidMask_;
  ui["slider_flags"] = slider_flags;

  auto mouse_button = lua.create_table();
  mouse_button["left"] = ImGuiMouseButton_Left;
  mouse_button["right"] = ImGuiMouseButton_Right;
  mouse_button["middle"] = ImGuiMouseButton_Middle;
  mouse_button["count"] = ImGuiMouseButton_COUNT;
  ui["mouse_button"] = mouse_button;

  auto mouse_cursor = lua.create_table();
  mouse_cursor["none"] = ImGuiMouseCursor_None;
  mouse_cursor["arrow"] = ImGuiMouseCursor_Arrow;
  mouse_cursor["text_input"] = ImGuiMouseCursor_TextInput;
  mouse_cursor["resize_all"] = ImGuiMouseCursor_ResizeAll;
  mouse_cursor["resize_ns"] = ImGuiMouseCursor_ResizeNS;
  mouse_cursor["resize_ew"] = ImGuiMouseCursor_ResizeEW;
  mouse_cursor["resize_nesw"] = ImGuiMouseCursor_ResizeNESW;
  mouse_cursor["resize_nwse"] = ImGuiMouseCursor_ResizeNWSE;
  mouse_cursor["hand"] = ImGuiMouseCursor_Hand;
  mouse_cursor["wait"] = ImGuiMouseCursor_Wait;
  mouse_cursor["progress"] = ImGuiMouseCursor_Progress;
  mouse_cursor["not_allowed"] = ImGuiMouseCursor_NotAllowed;
  ui["mouse_cursor"] = mouse_cursor;

  auto mouse_source = lua.create_table();
  mouse_source["mouse"] = ImGuiMouseSource_Mouse;
  mouse_source["touch_screen"] = ImGuiMouseSource_TouchScreen;
  mouse_source["pen"] = ImGuiMouseSource_Pen;
  ui["mouse_source"] = mouse_source;

  auto table_flags = lua.create_table();
  table_flags["none"] = ImGuiTableFlags_None;
  table_flags["resizable"] = ImGuiTableFlags_Resizable;
  table_flags["reorderable"] = ImGuiTableFlags_Reorderable;
  table_flags["hideable"] = ImGuiTableFlags_Hideable;
  table_flags["sortable"] = ImGuiTableFlags_Sortable;
  table_flags["no_saved_settings"] = ImGuiTableFlags_NoSavedSettings;
  table_flags["context_menu_in_body"] = ImGuiTableFlags_ContextMenuInBody;
  table_flags["row_bg"] = ImGuiTableFlags_RowBg;
  table_flags["borders_inner_h"] = ImGuiTableFlags_BordersInnerH;
  table_flags["borders_outer_h"] = ImGuiTableFlags_BordersOuterH;
  table_flags["borders_inner_v"] = ImGuiTableFlags_BordersInnerV;
  table_flags["borders_outer_v"] = ImGuiTableFlags_BordersOuterV;
  table_flags["borders_h"] = ImGuiTableFlags_BordersH;
  table_flags["borders_v"] = ImGuiTableFlags_BordersV;
  table_flags["borders_inner"] = ImGuiTableFlags_BordersInner;
  table_flags["borders_outer"] = ImGuiTableFlags_BordersOuter;
  table_flags["borders"] = ImGuiTableFlags_Borders;
  table_flags["no_borders_in_body"] = ImGuiTableFlags_NoBordersInBody;
  table_flags["no_borders_in_body_until_resize"] =
      ImGuiTableFlags_NoBordersInBodyUntilResize;
  table_flags["sizing_fixed_fit"] = ImGuiTableFlags_SizingFixedFit;
  table_flags["sizing_fixed_same"] = ImGuiTableFlags_SizingFixedSame;
  table_flags["sizing_stretch_prop"] = ImGuiTableFlags_SizingStretchProp;
  table_flags["sizing_stretch_same"] = ImGuiTableFlags_SizingStretchSame;
  table_flags["no_host_extend_x"] = ImGuiTableFlags_NoHostExtendX;
  table_flags["no_host_extend_y"] = ImGuiTableFlags_NoHostExtendY;
  table_flags["no_keep_columns_visible"] = ImGuiTableFlags_NoKeepColumnsVisible;
  table_flags["precise_widths"] = ImGuiTableFlags_PreciseWidths;
  table_flags["no_clip"] = ImGuiTableFlags_NoClip;
  table_flags["pad_outer_x"] = ImGuiTableFlags_PadOuterX;
  table_flags["no_pad_outer_x"] = ImGuiTableFlags_NoPadOuterX;
  table_flags["no_pad_inner_x"] = ImGuiTableFlags_NoPadInnerX;
  table_flags["scroll_x"] = ImGuiTableFlags_ScrollX;
  table_flags["scroll_y"] = ImGuiTableFlags_ScrollY;
  table_flags["sort_multi"] = ImGuiTableFlags_SortMulti;
  table_flags["sort_tristate"] = ImGuiTableFlags_SortTristate;
  table_flags["highlight_hovered_column"] =
      ImGuiTableFlags_HighlightHoveredColumn;
  table_flags["sizing_mask"] = ImGuiTableFlags_SizingMask_;
  ui["table_flags"] = table_flags;

  auto table_column_flags = lua.create_table();
  table_column_flags["none"] = ImGuiTableColumnFlags_None;
  table_column_flags["disabled"] = ImGuiTableColumnFlags_Disabled;
  table_column_flags["default_hide"] = ImGuiTableColumnFlags_DefaultHide;
  table_column_flags["default_sort"] = ImGuiTableColumnFlags_DefaultSort;
  table_column_flags["width_stretch"] = ImGuiTableColumnFlags_WidthStretch;
  table_column_flags["width_fixed"] = ImGuiTableColumnFlags_WidthFixed;
  table_column_flags["no_resize"] = ImGuiTableColumnFlags_NoResize;
  table_column_flags["no_reorder"] = ImGuiTableColumnFlags_NoReorder;
  table_column_flags["no_hide"] = ImGuiTableColumnFlags_NoHide;
  table_column_flags["no_clip"] = ImGuiTableColumnFlags_NoClip;
  table_column_flags["no_sort"] = ImGuiTableColumnFlags_NoSort;
  table_column_flags["no_sort_ascending"] =
      ImGuiTableColumnFlags_NoSortAscending;
  table_column_flags["no_sort_descending"] =
      ImGuiTableColumnFlags_NoSortDescending;
  table_column_flags["no_header_label"] = ImGuiTableColumnFlags_NoHeaderLabel;
  table_column_flags["no_header_width"] = ImGuiTableColumnFlags_NoHeaderWidth;
  table_column_flags["prefer_sort_ascending"] =
      ImGuiTableColumnFlags_PreferSortAscending;
  table_column_flags["prefer_sort_descending"] =
      ImGuiTableColumnFlags_PreferSortDescending;
  table_column_flags["indent_enable"] = ImGuiTableColumnFlags_IndentEnable;
  table_column_flags["indent_disable"] = ImGuiTableColumnFlags_IndentDisable;
  table_column_flags["angled_header"] = ImGuiTableColumnFlags_AngledHeader;
  table_column_flags["is_enabled"] = ImGuiTableColumnFlags_IsEnabled;
  table_column_flags["is_visible"] = ImGuiTableColumnFlags_IsVisible;
  table_column_flags["is_sorted"] = ImGuiTableColumnFlags_IsSorted;
  table_column_flags["is_hovered"] = ImGuiTableColumnFlags_IsHovered;
  table_column_flags["width_mask"] = ImGuiTableColumnFlags_WidthMask_;
  table_column_flags["indent_mask"] = ImGuiTableColumnFlags_IndentMask_;
  table_column_flags["status_mask"] = ImGuiTableColumnFlags_StatusMask_;
  table_column_flags["no_direct_resize"] =
      ImGuiTableColumnFlags_NoDirectResize_;
  ui["table_column_flags"] = table_column_flags;

  auto table_row_flags = lua.create_table();
  table_row_flags["none"] = ImGuiTableRowFlags_None;
  table_row_flags["headers"] = ImGuiTableRowFlags_Headers;
  ui["table_row_flags"] = table_row_flags;

  auto table_bg_target = lua.create_table();
  table_bg_target["none"] = ImGuiTableBgTarget_None;
  table_bg_target["row_bg0"] = ImGuiTableBgTarget_RowBg0;
  table_bg_target["row_bg1"] = ImGuiTableBgTarget_RowBg1;
  table_bg_target["cell_bg"] = ImGuiTableBgTarget_CellBg;
  ui["table_bg_target"] = table_bg_target;

  auto list_clipper_flags = lua.create_table();
  list_clipper_flags["none"] = ImGuiListClipperFlags_None;
  list_clipper_flags["no_set_table_row_counters"] =
      ImGuiListClipperFlags_NoSetTableRowCounters;
  ui["list_clipper_flags"] = list_clipper_flags;

  auto multi_select_flags = lua.create_table();
  multi_select_flags["none"] = ImGuiMultiSelectFlags_None;
  multi_select_flags["single_select"] = ImGuiMultiSelectFlags_SingleSelect;
  multi_select_flags["no_select_all"] = ImGuiMultiSelectFlags_NoSelectAll;
  multi_select_flags["no_range_select"] = ImGuiMultiSelectFlags_NoRangeSelect;
  multi_select_flags["no_auto_select"] = ImGuiMultiSelectFlags_NoAutoSelect;
  multi_select_flags["no_auto_clear"] = ImGuiMultiSelectFlags_NoAutoClear;
  multi_select_flags["no_auto_clear_on_reselect"] =
      ImGuiMultiSelectFlags_NoAutoClearOnReselect;
  multi_select_flags["box_select1d"] = ImGuiMultiSelectFlags_BoxSelect1d;
  multi_select_flags["box_select2d"] = ImGuiMultiSelectFlags_BoxSelect2d;
  multi_select_flags["box_select_no_scroll"] =
      ImGuiMultiSelectFlags_BoxSelectNoScroll;
  multi_select_flags["clear_on_escape"] = ImGuiMultiSelectFlags_ClearOnEscape;
  multi_select_flags["clear_on_click_void"] =
      ImGuiMultiSelectFlags_ClearOnClickVoid;
  multi_select_flags["scope_window"] = ImGuiMultiSelectFlags_ScopeWindow;
  multi_select_flags["scope_rect"] = ImGuiMultiSelectFlags_ScopeRect;
  multi_select_flags["select_on_click"] = ImGuiMultiSelectFlags_SelectOnClick;
  multi_select_flags["select_on_click_release"] =
      ImGuiMultiSelectFlags_SelectOnClickRelease;
  multi_select_flags["nav_wrap_x"] = ImGuiMultiSelectFlags_NavWrapX;
  ui["multi_select_flags"] = multi_select_flags;

  auto selection_request_type = lua.create_table();
  selection_request_type["none"] = ImGuiSelectionRequestType_None;
  selection_request_type["set_all"] = ImGuiSelectionRequestType_SetAll;
  selection_request_type["set_range"] = ImGuiSelectionRequestType_SetRange;
  ui["selection_request_type"] = selection_request_type;

  auto viewport_flags = lua.create_table();
  viewport_flags["none"] = ImGuiViewportFlags_None;
  viewport_flags["is_platform_window"] = ImGuiViewportFlags_IsPlatformWindow;
  viewport_flags["is_platform_monitor"] = ImGuiViewportFlags_IsPlatformMonitor;
  viewport_flags["owned_by_app"] = ImGuiViewportFlags_OwnedByApp;
  viewport_flags["no_decoration"] = ImGuiViewportFlags_NoDecoration;
  viewport_flags["no_task_bar_icon"] = ImGuiViewportFlags_NoTaskBarIcon;
  viewport_flags["no_focus_on_appearing"] =
      ImGuiViewportFlags_NoFocusOnAppearing;
  viewport_flags["no_focus_on_click"] = ImGuiViewportFlags_NoFocusOnClick;
  viewport_flags["no_inputs"] = ImGuiViewportFlags_NoInputs;
  viewport_flags["no_renderer_clear"] = ImGuiViewportFlags_NoRendererClear;
  viewport_flags["no_auto_merge"] = ImGuiViewportFlags_NoAutoMerge;
  viewport_flags["top_most"] = ImGuiViewportFlags_TopMost;
  viewport_flags["can_host_other_windows"] =
      ImGuiViewportFlags_CanHostOtherWindows;
  viewport_flags["is_minimized"] = ImGuiViewportFlags_IsMinimized;
  viewport_flags["is_focused"] = ImGuiViewportFlags_IsFocused;
  ui["viewport_flags"] = viewport_flags;

  // --- Lua-side convenience wrappers
  // Formatting goes through string.format when extra args are given, so
  // literal '%' is safe when called as ui.text("100%") with no args
  lua.safe_script(R"LUA(
        local ui = wmtk.ui
        local strfmt = string.format
        local function fmt_or_raw(f, ...)
            if select('#', ...) == 0 then return f end
            return strfmt(f, ...)
        end

        ui.text            = function(f, ...) ui._text(fmt_or_raw(f, ...)) end
        ui.text_colored    = function(c, f, ...)
            local r,g,b,a = ui._unpack_color(c)
            ui._text_colored(r,g,b,a, fmt_or_raw(f, ...))
        end
        ui.text_disabled   = function(f, ...) ui._text_disabled(fmt_or_raw(f, ...)) end
        ui.text_wrapped    = function(f, ...) ui._text_wrapped(fmt_or_raw(f, ...)) end
        ui.bullet_text     = function(f, ...) ui._bullet_text(fmt_or_raw(f, ...)) end
        ui.label_text      = function(l, f, ...) ui._label_text(l, fmt_or_raw(f, ...)) end
        ui.separator_text  = function(l) ui._separator_text(l) end

        ui.push_style_color = function(idx, ...)
            local r,g,b,a = ui._unpack_color(...)
            ui._push_style_color(idx, r,g,b,a)
        end
        ui.color_edit4 = function(label, col, flags)
            local r,g,b,a = ui._unpack_color(col)
            local t = ui._color_edit4(label, r,g,b,a, flags or 0)
            return { r=t.r, g=t.g, b=t.b, a=t.a }, t.changed
        end
    )LUA",
                  sol::script_pass_on_error);
}

} // namespace wmtk_imgui_bind
