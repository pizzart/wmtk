// wmtk ImGui Lua bindings — `wmtk.ui` table.
//
// Immediate-mode API mirroring Dear ImGui, snake_case names. Everything must
// be called from wmtk.on_imgui() while the ImGui frame is open (between
// NewFrame and Render). Calls outside a frame are safe no-ops.
//
// Value widgets are immediate-mode: pass the current value, assign the
// result back, e.g.  hp = ui.slider_int("HP", hp, 0, 100).
// Most value widgets return (changed, value).
//
// Formatting: ui.text()/text_colored()/etc. take a Lua format string
// (string.format semantics); with no extra args the string is used raw.
// Colors accept a table {r,g,b,a} (0..1) or {x,y,z,w}, or separate numbers.
//
// Windows: ui.begin(name[, flags]) -> bool ; ui.end_()  (end_ because
// `end` is a Lua keyword). Always call end_() even when begin() is false.

#include "imgui_bind.h"

#include "imgui.h"

#include <sol/sol.hpp>

#include <cfloat>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <tuple>
#include <unordered_map>

namespace {

// ---------------------------------------------------------------------------
// helpers
// ---------------------------------------------------------------------------

bool ui_ready()
{
    return ImGui::GetCurrentContext() != nullptr;
}

double obj_num(sol::object o, double def = 0.0)
{
    if (o.is<double>())  return o.as<double>();
    if (o.is<int>())     return static_cast<double>(o.as<int>());
    if (o.is<int64_t>()) return static_cast<double>(o.as<int64_t>());
    return def;
}

int obj_int(sol::object o, int def = 0)
{
    return static_cast<int>(obj_num(o, def));
}

// ---------------------------------------------------------------------------
// key names -> ImGuiKey
// ---------------------------------------------------------------------------

const std::unordered_map<std::string, ImGuiKey>& key_names()
{
    static const std::unordered_map<std::string, ImGuiKey> m = [] {
        std::unordered_map<std::string, ImGuiKey> t;
        auto add = [&t](const char* name, ImGuiKey k) { t[name] = k; };
        add("escape", ImGuiKey_Escape);   add("esc", ImGuiKey_Escape);
        add("enter", ImGuiKey_Enter);     add("return", ImGuiKey_Enter);
        add("tab", ImGuiKey_Tab);         add("space", ImGuiKey_Space);
        add("backspace", ImGuiKey_Backspace);
        add("delete", ImGuiKey_Delete);   add("del", ImGuiKey_Delete);
        add("insert", ImGuiKey_Insert);   add("ins", ImGuiKey_Insert);
        add("home", ImGuiKey_Home);       add("end", ImGuiKey_End);
        add("page_up", ImGuiKey_PageUp);  add("page_down", ImGuiKey_PageDown);
        add("up", ImGuiKey_UpArrow);      add("down", ImGuiKey_DownArrow);
        add("left", ImGuiKey_LeftArrow);  add("right", ImGuiKey_RightArrow);
        add("menu", ImGuiKey_Menu);
        add("left_ctrl", ImGuiKey_LeftCtrl);     add("lctrl", ImGuiKey_LeftCtrl);
        add("left_shift", ImGuiKey_LeftShift);   add("lshift", ImGuiKey_LeftShift);
        add("left_alt", ImGuiKey_LeftAlt);       add("lalt", ImGuiKey_LeftAlt);
        add("left_super", ImGuiKey_LeftSuper);   add("lsuper", ImGuiKey_LeftSuper);
        add("right_ctrl", ImGuiKey_RightCtrl);   add("rctrl", ImGuiKey_RightCtrl);
        add("right_shift", ImGuiKey_RightShift); add("rshift", ImGuiKey_RightShift);
        add("right_alt", ImGuiKey_RightAlt);     add("ralt", ImGuiKey_RightAlt);
        add("right_super", ImGuiKey_RightSuper); add("rsuper", ImGuiKey_RightSuper);
        add("caps_lock", ImGuiKey_CapsLock);     add("num_lock", ImGuiKey_NumLock);
        add("scroll_lock", ImGuiKey_ScrollLock); add("pause", ImGuiKey_Pause);
        add("print_screen", ImGuiKey_PrintScreen);
        add("mouse_left", ImGuiKey_MouseLeft);   add("mouse_right", ImGuiKey_MouseRight);
        add("mouse_middle", ImGuiKey_MouseMiddle);
        add("mouse_x1", ImGuiKey_MouseX1);       add("mouse_x2", ImGuiKey_MouseX2);
        add("mouse_wheel_x", ImGuiKey_MouseWheelX);
        add("mouse_wheel_y", ImGuiKey_MouseWheelY);
        add("grave", ImGuiKey_GraveAccent);      add("tilde", ImGuiKey_GraveAccent);
        add("minus", ImGuiKey_Minus);            add("equal", ImGuiKey_Equal);
        add("left_bracket", ImGuiKey_LeftBracket);
        add("right_bracket", ImGuiKey_RightBracket);
        add("backslash", ImGuiKey_Backslash);    add("semicolon", ImGuiKey_Semicolon);
        add("apostrophe", ImGuiKey_Apostrophe);  add("comma", ImGuiKey_Comma);
        add("period", ImGuiKey_Period);          add("slash", ImGuiKey_Slash);
        add("oem102", ImGuiKey_Oem102);
        for (int i = 0; i < 26; ++i) {
            char n[2] = { static_cast<char>('a' + i), 0 };
            add(n, static_cast<ImGuiKey>(ImGuiKey_A + i));
        }
        for (int i = 0; i < 10; ++i) {
            char n[2] = { static_cast<char>('0' + i), 0 };
            add(n, static_cast<ImGuiKey>(ImGuiKey_0 + i));
        }
        for (int i = 1; i <= 12; ++i) {
            char n[8];
            snprintf(n, sizeof(n), "f%d", i);
            add(n, static_cast<ImGuiKey>(ImGuiKey_F1 + i - 1));
        }
        return t;
    }();
    return m;
}

ImGuiKey as_key(sol::object k)
{
    if (k.is<double>() || k.is<int>() || k.is<int64_t>())
        return static_cast<ImGuiKey>(static_cast<int>(obj_num(k)));
    if (!k.is<std::string>()) return ImGuiKey_None;
    std::string s = k.as<std::string>();
    for (auto& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    auto it = key_names().find(s);
    return it != key_names().end() ? it->second : ImGuiKey_None;
}

// ---------------------------------------------------------------------------
// InputText buffer slots (persistent per label)
// ---------------------------------------------------------------------------

struct InputSlot
{
    std::string buf;        // raw buffer handed to ImGui (capacity incl. NUL)
    std::string committed;  // last text we returned to Lua
};

std::unordered_map<std::string, InputSlot>& input_slots()
{
    static std::unordered_map<std::string, InputSlot> m;
    return m;
}

std::tuple<bool, std::string> input_text_run(
    const std::string& label, const std::string* value, int flags,
    const ImVec2& size, const char* hint, bool multiline)
{
    if (!ui_ready()) return { false, value ? *value : std::string() };

    InputSlot& slot = input_slots()[label];

    // External change: Lua passed a value different from what we last
    // returned -> adopt it (resets cursor, correct for programmatic set).
    if (value != nullptr && *value != slot.committed) {
        slot.buf.assign(*value);
        slot.committed = *value;
    }
    if (slot.buf.empty()) slot.buf.assign(256, '\0');

    // Ensure spare room so typing isn't truncated at the old length.
    size_t len = strnlen(slot.buf.data(), slot.buf.size());
    size_t want = std::max<size_t>(256, len + 64);
    if (slot.buf.size() < want) slot.buf.resize(want, '\0');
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
        changed = ImGui::InputText(label.c_str(), slot.buf.data(),
                                   slot.buf.size(), f);
    }

    size_t n = strnlen(slot.buf.data(), slot.buf.size());
    slot.committed.assign(slot.buf.data(), n);
    return { changed, slot.committed };
}

// Pulls an optional string `value` arg out of a sol::optional<sol::object>.
const std::string* opt_str(sol::optional<sol::object>& value, std::string& storage)
{
    if (value && value->is<std::string>()) {
        storage = value->as<std::string>();
        return &storage;
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// registration
// ---------------------------------------------------------------------------

} // namespace

namespace wmtk_imgui_bind {

void register_all(sol::state& lua)
{
    sol::object existing = lua["wmtk"];
    sol::table wmtk;
    if (existing.is<sol::table>())
        wmtk = existing.as<sol::table>();
    else {
        wmtk = lua.create_table();
        lua["wmtk"] = wmtk;
    }

    sol::table ui = lua.create_table();
    wmtk["ui"] = ui;

    // -- windows ------------------------------------------------------------
    ui.set_function("begin", [](sol::object name, sol::optional<int> flags) {
        if (!ui_ready()) return false;
        return ImGui::Begin(name.as<std::string>().c_str(), nullptr,
                            static_cast<ImGuiWindowFlags>(flags.value_or(0)));
    });
    ui.set_function("end_", [] {
        if (ui_ready()) ImGui::End();
    });
    ui.set_function("is_window_appearing", [] {
        return ui_ready() && ImGui::IsWindowAppearing();
    });

    ui.set_function("begin_child", [](sol::object id, sol::optional<double> w,
                                      sol::optional<double> h, sol::optional<bool> border,
                                      sol::optional<int> flags) {
        if (!ui_ready()) return false;
        ImGuiChildFlags cf = border.value_or(false) ? ImGuiChildFlags_Border : ImGuiChildFlags_None;
        return ImGui::BeginChild(id.as<std::string>().c_str(),
                                 ImVec2(static_cast<float>(w.value_or(0)),
                                        static_cast<float>(h.value_or(0))),
                                 cf, static_cast<ImGuiWindowFlags>(flags.value_or(0)));
    });
    ui.set_function("end_child", [] {
        if (ui_ready()) ImGui::EndChild();
    });

    ui.set_function("set_next_window_pos", [](sol::object x, sol::object y, sol::optional<int> cond) {
        if (!ui_ready()) return;
        ImGui::SetNextWindowPos(ImVec2(static_cast<float>(obj_num(x)),
                                       static_cast<float>(obj_num(y))),
                                static_cast<ImGuiCond>(cond.value_or(0)));
    });
    ui.set_function("set_next_window_size", [](sol::object w, sol::object h, sol::optional<int> cond) {
        if (!ui_ready()) return;
        ImGui::SetNextWindowSize(ImVec2(static_cast<float>(obj_num(w)),
                                        static_cast<float>(obj_num(h))),
                                 static_cast<ImGuiCond>(cond.value_or(0)));
    });
    ui.set_function("set_next_window_collapsed", [](bool c, sol::optional<int> cond) {
        if (ui_ready()) ImGui::SetNextWindowCollapsed(c, static_cast<ImGuiCond>(cond.value_or(0)));
    });
    ui.set_function("set_next_window_focus", [] {
        if (ui_ready()) ImGui::SetNextWindowFocus();
    });
    ui.set_function("set_next_window_bg_alpha", [](double a) {
        if (ui_ready()) ImGui::SetNextWindowBgAlpha(static_cast<float>(a));
    });
    ui.set_function("set_next_window_scroll", [](double x, double y) {
        if (ui_ready()) ImGui::SetNextWindowScroll(ImVec2(static_cast<float>(x), static_cast<float>(y)));
    });

    // -- widgets --------------------------------------------------------------
    ui.set_function("button", [](sol::object label, sol::optional<double> w,
                                 sol::optional<double> h) {
        if (!ui_ready()) return false;
        return ImGui::Button(label.as<std::string>().c_str(),
                             ImVec2(static_cast<float>(w.value_or(0)),
                                    static_cast<float>(h.value_or(0))));
    });
    ui.set_function("small_button", [](sol::object label) {
        return ui_ready() && ImGui::SmallButton(label.as<std::string>().c_str());
    });
    ui.set_function("arrow_button", [](sol::object id, sol::object dir) {
        if (!ui_ready()) return false;
        static const std::unordered_map<std::string, ImGuiDir> dirs = {
            {"left", ImGuiDir_Left}, {"right", ImGuiDir_Right},
            {"up", ImGuiDir_Up},     {"down", ImGuiDir_Down},
        };
        ImGuiDir d = ImGuiDir_Left;
        if (dir.is<std::string>()) {
            auto it = dirs.find(dir.as<std::string>());
            d = it != dirs.end() ? it->second : ImGuiDir_Left;
        } else {
            d = static_cast<ImGuiDir>(obj_int(dir));
        }
        return ImGui::ArrowButton(id.as<std::string>().c_str(), d);
    });
    ui.set_function("checkbox", [](sol::object label, bool v) {
        if (!ui_ready()) return v;
        bool b = v;
        ImGui::Checkbox(label.as<std::string>().c_str(), &b);
        return b;
    });
    ui.set_function("radio_button", [](sol::object label, bool active) {
        return ui_ready() && ImGui::RadioButton(label.as<std::string>().c_str(), active);
    });
    ui.set_function("radio_button_int", [](sol::object label, sol::object v, sol::object btn) {
        int cur = obj_int(v);
        if (ui_ready() && ImGui::RadioButton(label.as<std::string>().c_str(), cur == obj_int(btn)))
            cur = obj_int(btn);
        return cur;
    });
    ui.set_function("selectable", [](sol::object label, sol::optional<bool> selected,
                                     sol::optional<double> w, sol::optional<double> h,
                                     sol::optional<int> flags) {
        if (!ui_ready()) return false;
        return ImGui::Selectable(label.as<std::string>().c_str(), selected.value_or(false),
                                 static_cast<ImGuiSelectableFlags>(flags.value_or(0)),
                                 ImVec2(static_cast<float>(w.value_or(0)),
                                        static_cast<float>(h.value_or(0))));
    });
    ui.set_function("progress_bar", [](double fraction, sol::optional<double> w,
                                       sol::optional<double> h, sol::optional<sol::object> overlay) {
        if (!ui_ready()) return;
        const char* ov = overlay && overlay->is<std::string>() ? overlay->as<std::string>().c_str() : nullptr;
        ImGui::ProgressBar(static_cast<float>(fraction),
                           ImVec2(static_cast<float>(w.value_or(-FLT_MIN)),
                                  static_cast<float>(h.value_or(0))), ov);
    });
    ui.set_function("bullet", [] { if (ui_ready()) ImGui::Bullet(); });
    ui.set_function("separator", [] { if (ui_ready()) ImGui::Separator(); });
    ui.set_function("spacing", [] { if (ui_ready()) ImGui::Spacing(); });
    ui.set_function("dummy", [](double w, double h) {
        if (ui_ready()) ImGui::Dummy(ImVec2(static_cast<float>(w), static_cast<float>(h)));
    });
    ui.set_function("indent", [](sol::optional<double> w) {
        if (ui_ready()) ImGui::Indent(static_cast<float>(w.value_or(0)));
    });
    ui.set_function("unindent", [](sol::optional<double> w) {
        if (ui_ready()) ImGui::Unindent(static_cast<float>(w.value_or(0)));
    });
    ui.set_function("same_line", [](sol::optional<double> offset, sol::optional<double> spacing) {
        if (ui_ready()) ImGui::SameLine(static_cast<float>(offset.value_or(0)),
                                        static_cast<float>(spacing.value_or(-1)));
    });
    ui.set_function("new_line", [] { if (ui_ready()) ImGui::NewLine(); });

    ui.set_function("tree_node", [](sol::object label, sol::optional<int> flags) {
        if (!ui_ready()) return false;
        return ImGui::TreeNodeEx(label.as<std::string>().c_str(),
                                 static_cast<ImGuiTreeNodeFlags>(flags.value_or(0)));
    });
    ui.set_function("tree_pop", [] { if (ui_ready()) ImGui::TreePop(); });
    ui.set_function("collapsing_header", [](sol::object label, sol::optional<int> flags) {
        if (!ui_ready()) return false;
        return ImGui::CollapsingHeader(label.as<std::string>().c_str(),
                                       static_cast<ImGuiTreeNodeFlags>(flags.value_or(0)));
    });

    // -- text (Lua-wrapped for string.format) ---------------------------------
    ui.set_function("_text", [](sol::object s) {
        if (ui_ready()) ImGui::TextUnformatted(s.as<std::string>().c_str());
    });
    ui.set_function("_text_colored", [](sol::object r, sol::object g, sol::object b,
                                      sol::object a, sol::object s) {
        if (!ui_ready()) return;
        ImGui::TextColored(ImVec4(static_cast<float>(obj_num(r)),
                                  static_cast<float>(obj_num(g)),
                                  static_cast<float>(obj_num(b)),
                                  static_cast<float>(obj_num(a, 1))),
                           "%s", s.as<std::string>().c_str());
    });
    ui.set_function("_text_disabled", [](sol::object s) {
        if (ui_ready()) ImGui::TextDisabled("%s", s.as<std::string>().c_str());
    });
    ui.set_function("_text_wrapped", [](sol::object s) {
        if (ui_ready()) ImGui::TextWrapped("%s", s.as<std::string>().c_str());
    });
    ui.set_function("_bullet_text", [](sol::object s) {
        if (ui_ready()) ImGui::BulletText("%s", s.as<std::string>().c_str());
    });
    ui.set_function("_label_text", [](sol::object label, sol::object s) {
        if (ui_ready()) ImGui::LabelText(label.as<std::string>().c_str(), "%s",
                                         s.as<std::string>().c_str());
    });
    ui.set_function("_separator_text", [](sol::object label) {
        if (ui_ready()) ImGui::SeparatorText(label.as<std::string>().c_str());
    });

    // color arg unpacker: table {r,g,b,a}/{x,y,z,w}/{1..4} or r,g,b[,a] numbers
    ui.set_function("_unpack_color", [](sol::object a, sol::optional<sol::object> b,
                                      sol::optional<sol::object> c,
                                      sol::optional<sol::object> d) {
        double r = 0, g = 0, bl = 0, al = 1;
        if (a.is<sol::table>()) {
            sol::table t = a.as<sol::table>();
            r  = obj_num(t["r"], obj_num(t["x"], obj_num(t[1])));
            g  = obj_num(t["g"], obj_num(t["y"], obj_num(t[2])));
            bl = obj_num(t["b"], obj_num(t["z"], obj_num(t[3])));
            al = obj_num(t["a"], obj_num(t["w"], obj_num(t[4], 1)));
        } else {
            r  = obj_num(a);
            g  = b ? obj_num(*b) : 0;
            bl = c ? obj_num(*c) : 0;
            al = d ? obj_num(*d) : 1;
        }
        return std::make_tuple(r, g, bl, al);
    });

    // -- value widgets ---------------------------------------------------------
    ui.set_function("slider_float", [](sol::object label, sol::object v,
                                        sol::object vmin, sol::object vmax,
                                        sol::optional<sol::object> format,
                                        sol::optional<int> flags) {
        float f = static_cast<float>(obj_num(v));
        const char* fmt = format && format->is<std::string>()
                              ? format->as<std::string>().c_str() : "%.3f";
        bool changed = ui_ready() && ImGui::SliderFloat(
            label.as<std::string>().c_str(), &f, static_cast<float>(obj_num(vmin)),
            static_cast<float>(obj_num(vmax)), fmt,
            static_cast<ImGuiSliderFlags>(flags.value_or(0)));
        return std::make_tuple(changed, static_cast<double>(f));
    });
    ui.set_function("slider_int", [](sol::object label, sol::object v,
                                      sol::object vmin, sol::object vmax,
                                      sol::optional<sol::object> format,
                                      sol::optional<int> flags) {
        int i = obj_int(v);
        const char* fmt = format && format->is<std::string>()
                              ? format->as<std::string>().c_str() : "%d";
        bool changed = ui_ready() && ImGui::SliderInt(
            label.as<std::string>().c_str(), &i, obj_int(vmin), obj_int(vmax), fmt,
            static_cast<ImGuiSliderFlags>(flags.value_or(0)));
        return std::make_tuple(changed, i);
    });
    ui.set_function("drag_float", [](sol::object label, sol::object v,
                                     sol::optional<double> speed,
                                     sol::optional<double> vmin,
                                     sol::optional<double> vmax,
                                     sol::optional<sol::object> format,
                                     sol::optional<int> flags) {
        float f = static_cast<float>(obj_num(v));
        const char* fmt = format && format->is<std::string>()
                              ? format->as<std::string>().c_str() : "%.3f";
        bool changed = ui_ready() && ImGui::DragFloat(
            label.as<std::string>().c_str(), &f, static_cast<float>(speed.value_or(1)),
            static_cast<float>(vmin.value_or(0)), static_cast<float>(vmax.value_or(0)),
            fmt, static_cast<ImGuiSliderFlags>(flags.value_or(0)));
        return std::make_tuple(changed, static_cast<double>(f));
    });
    ui.set_function("drag_int", [](sol::object label, sol::object v,
                                   sol::optional<double> speed,
                                   sol::optional<int> vmin,
                                   sol::optional<int> vmax,
                                   sol::optional<sol::object> format,
                                   sol::optional<int> flags) {
        int i = obj_int(v);
        const char* fmt = format && format->is<std::string>()
                              ? format->as<std::string>().c_str() : "%d";
        bool changed = ui_ready() && ImGui::DragInt(
            label.as<std::string>().c_str(), &i, static_cast<float>(speed.value_or(1)),
            vmin.value_or(0), vmax.value_or(0), fmt,
            static_cast<ImGuiSliderFlags>(flags.value_or(0)));
        return std::make_tuple(changed, i);
    });
    ui.set_function("input_float", [](sol::object label, sol::object v,
                                      sol::optional<double> step,
                                      sol::optional<double> step_fast,
                                      sol::optional<sol::object> format,
                                      sol::optional<int> flags) {
        float f = static_cast<float>(obj_num(v));
        const char* fmt = format && format->is<std::string>()
                              ? format->as<std::string>().c_str() : "%.3f";
        bool changed = ui_ready() && ImGui::InputFloat(
            label.as<std::string>().c_str(), &f, static_cast<float>(step.value_or(0)),
            static_cast<float>(step_fast.value_or(0)), fmt,
            static_cast<ImGuiInputTextFlags>(flags.value_or(0)));
        return std::make_tuple(changed, static_cast<double>(f));
    });
    ui.set_function("input_int", [](sol::object label, sol::object v,
                                    sol::optional<int> step,
                                    sol::optional<int> step_fast,
                                    sol::optional<int> flags) {
        int i = obj_int(v);
        bool changed = ui_ready() && ImGui::InputInt(
            label.as<std::string>().c_str(), &i, step.value_or(1),
            step_fast.value_or(100), static_cast<ImGuiInputTextFlags>(flags.value_or(0)));
        return std::make_tuple(changed, i);
    });

    // input_text(label, value?, flags?) -> changed, text
    ui.set_function("input_text", [](sol::object label, sol::optional<sol::object> value,
                                     sol::optional<int> flags) {
        std::string v;
        return input_text_run(label.as<std::string>(), opt_str(value, v),
                              flags.value_or(0), ImVec2(0, 0), nullptr, false);
    });
    // input_text_with_hint(label, hint, value?, flags?) -> changed, text
    ui.set_function("input_text_with_hint", [](sol::object label, sol::object hint,
                                               sol::optional<sol::object> value,
                                               sol::optional<int> flags) {
        std::string v;
        return input_text_run(label.as<std::string>(), opt_str(value, v),
                              flags.value_or(0), ImVec2(0, 0),
                              hint.as<std::string>().c_str(), false);
    });
    // input_text_multiline(label, value?, w, h, flags?) -> changed, text
    ui.set_function("input_text_multiline", [](sol::object label,
                                               sol::optional<sol::object> value,
                                               sol::optional<double> w,
                                               sol::optional<double> h,
                                               sol::optional<int> flags) {
        std::string v;
        ImVec2 size(static_cast<float>(w.value_or(0)),
                    static_cast<float>(h.value_or(0)));
        return input_text_run(label.as<std::string>(), opt_str(value, v),
                              flags.value_or(0), size, nullptr, true);
    });

    // combo(label, current_1based, items_table, popup_max_height?) -> new index
    ui.set_function("combo", [](sol::object label, sol::object current,
                                sol::object items, sol::optional<double> popup_h) {
        if (!ui_ready() || !items.is<sol::table>()) return obj_int(current);
        sol::table t = items.as<sol::table>();
        int cur = obj_int(current);
        std::string preview;
        if (sol::object pv = t[cur]; pv.is<std::string>()) preview = pv.as<std::string>();
        if (popup_h.has_value())
            ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0),
                                                ImVec2(FLT_MAX, static_cast<float>(*popup_h)));
        if (!ImGui::BeginCombo(label.as<std::string>().c_str(), preview.c_str()))
            return cur;
        int picked = cur;
        for (int i = 1;; ++i) {
            sol::object it = t[i];
            if (it.get_type() == sol::type::nil) break;
            std::string s = it.is<std::string>() ? it.as<std::string>()
                                                 : std::to_string(obj_num(it));
            if (ImGui::Selectable(s.c_str(), i == cur))
                picked = i;
        }
        ImGui::EndCombo();
        return picked;
    });

    // color_edit4(label, r,g,b,a, flags?) -> {r=,g=,b=,a=}
    ui.set_function("_color_edit4", [&lua](sol::object label, sol::object r, sol::object g,
                                       sol::object b, sol::object a, sol::optional<int> flags) {
        float col[4] = { static_cast<float>(obj_num(r)), static_cast<float>(obj_num(g)),
                         static_cast<float>(obj_num(b)), static_cast<float>(obj_num(a, 1)) };
        bool edited = ui_ready() && ImGui::ColorEdit4(
            label.as<std::string>().c_str(), col,
            static_cast<ImGuiColorEditFlags>(flags.value_or(0)));
        sol::table out = lua.create_table();
        out["r"] = static_cast<double>(col[0]);
        out["g"] = static_cast<double>(col[1]);
        out["b"] = static_cast<double>(col[2]);
        out["a"] = static_cast<double>(col[3]);
        out["changed"] = edited;
        return out;
    });

    // -- input state ------------------------------------------------------------
    ui.set_function("is_key_pressed", [](sol::object key, sol::optional<bool> repeat) {
        return ui_ready() && ImGui::IsKeyPressed(as_key(key), repeat.value_or(true));
    });
    ui.set_function("is_key_down", [](sol::object key) {
        return ui_ready() && ImGui::IsKeyDown(as_key(key));
    });
    ui.set_function("is_key_released", [](sol::object key) {
        return ui_ready() && ImGui::IsKeyReleased(as_key(key));
    });
    ui.set_function("is_mouse_clicked", [](sol::optional<int> btn) {
        return ui_ready() && ImGui::IsMouseClicked(
            static_cast<ImGuiMouseButton>(btn.value_or(0)));
    });
    ui.set_function("is_mouse_down", [](sol::optional<int> btn) {
        return ui_ready() && ImGui::IsMouseDown(
            static_cast<ImGuiMouseButton>(btn.value_or(0)));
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
    ui.set_function("is_item_active", [] {
        return ui_ready() && ImGui::IsItemActive();
    });
    ui.set_function("is_item_focused", [] {
        return ui_ready() && ImGui::IsItemFocused();
    });
    ui.set_function("is_item_edited", [] {
        return ui_ready() && ImGui::IsItemEdited();
    });
    ui.set_function("is_item_activated", [] {
        return ui_ready() && ImGui::IsItemActivated();
    });
    ui.set_function("is_item_deactivated", [] {
        return ui_ready() && ImGui::IsItemDeactivated();
    });
    ui.set_function("is_item_visible", [] {
        return ui_ready() && ImGui::IsItemVisible();
    });

    ui.set_function("get_item_rect_min", []() -> std::tuple<double, double> {
        ImVec2 p = ui_ready() ? ImGui::GetItemRectMin() : ImVec2(0, 0);
        return { p.x, p.y };
    });
    ui.set_function("get_item_rect_max", []() -> std::tuple<double, double> {
        ImVec2 p = ui_ready() ? ImGui::GetItemRectMax() : ImVec2(0, 0);
        return { p.x, p.y };
    });
    ui.set_function("get_item_rect_size", []() -> std::tuple<double, double> {
        ImVec2 p = ui_ready() ? ImGui::GetItemRectSize() : ImVec2(0, 0);
        return { p.x, p.y };
    });

    ui.set_function("set_keyboard_focus_here", [](sol::optional<int> offset) {
        // ImGui offset: 0 = next widget (default), -1 = previous widget.
        if (ui_ready()) ImGui::SetKeyboardFocusHere(offset.value_or(0));
    });
    ui.set_function("set_item_default_focus", [] {
        if (ui_ready()) ImGui::SetItemDefaultFocus();
    });
    ui.set_function("set_next_item_width", [](double w) {
        if (ui_ready()) ImGui::SetNextItemWidth(static_cast<float>(w));
    });
    ui.set_function("push_text_wrap_pos", [](sol::optional<double> x) {
        if (ui_ready()) ImGui::PushTextWrapPos(static_cast<float>(x.value_or(0)));
    });
    ui.set_function("pop_text_wrap_pos", [] {
        if (ui_ready()) ImGui::PopTextWrapPos();
    });

    // -- scrolling ----------------------------------------------------------------
    ui.set_function("get_scroll_x", [] { return ui_ready() ? static_cast<double>(ImGui::GetScrollX()) : 0.0; });
    ui.set_function("get_scroll_y", [] { return ui_ready() ? static_cast<double>(ImGui::GetScrollY()) : 0.0; });
    ui.set_function("get_scroll_max_x", [] { return ui_ready() ? static_cast<double>(ImGui::GetScrollMaxX()) : 0.0; });
    ui.set_function("get_scroll_max_y", [] { return ui_ready() ? static_cast<double>(ImGui::GetScrollMaxY()) : 0.0; });
    ui.set_function("set_scroll_x", [](double v) { if (ui_ready()) ImGui::SetScrollX(static_cast<float>(v)); });
    ui.set_function("set_scroll_y", [](double v) { if (ui_ready()) ImGui::SetScrollY(static_cast<float>(v)); });
    ui.set_function("set_scroll_here_x", [](sol::optional<double> ratio) {
        if (ui_ready()) ImGui::SetScrollHereX(static_cast<float>(ratio.value_or(0.5)));
    });
    ui.set_function("set_scroll_here_y", [](sol::optional<double> ratio) {
        if (ui_ready()) ImGui::SetScrollHereY(static_cast<float>(ratio.value_or(0.5)));
    });
    ui.set_function("set_scroll_from_pos_x", [](double pos, sol::optional<double> ratio) {
        if (ui_ready()) ImGui::SetScrollFromPosX(static_cast<float>(pos), static_cast<float>(ratio.value_or(0.5)));
    });
    ui.set_function("set_scroll_from_pos_y", [](double pos, sol::optional<double> ratio) {
        if (ui_ready()) ImGui::SetScrollFromPosY(static_cast<float>(pos), static_cast<float>(ratio.value_or(0.5)));
    });

    // -- cursor / metrics -----------------------------------------------------------
    ui.set_function("get_cursor_pos", []() -> std::tuple<double, double> {
        ImVec2 p = ui_ready() ? ImGui::GetCursorPos() : ImVec2(0, 0);
        return { p.x, p.y };
    });
    ui.set_function("set_cursor_pos", [](double x, double y) {
        if (ui_ready()) ImGui::SetCursorPos(ImVec2(static_cast<float>(x), static_cast<float>(y)));
    });
    ui.set_function("get_cursor_screen_pos", []() -> std::tuple<double, double> {
        ImVec2 p = ui_ready() ? ImGui::GetCursorScreenPos() : ImVec2(0, 0);
        return { p.x, p.y };
    });
    ui.set_function("set_cursor_screen_pos", [](double x, double y) {
        if (ui_ready()) ImGui::SetCursorScreenPos(ImVec2(static_cast<float>(x), static_cast<float>(y)));
    });
    ui.set_function("get_content_region_avail", []() -> std::tuple<double, double> {
        ImVec2 p = ui_ready() ? ImGui::GetContentRegionAvail() : ImVec2(0, 0);
        return { p.x, p.y };
    });
    ui.set_function("get_window_pos", []() -> std::tuple<double, double> {
        ImVec2 p = ui_ready() ? ImGui::GetWindowPos() : ImVec2(0, 0);
        return { p.x, p.y };
    });
    ui.set_function("get_window_size", []() -> std::tuple<double, double> {
        ImVec2 p = ui_ready() ? ImGui::GetWindowSize() : ImVec2(0, 0);
        return { p.x, p.y };
    });
    ui.set_function("get_text_line_height", [] {
        return ui_ready() ? static_cast<double>(ImGui::GetTextLineHeight()) : 0.0;
    });
    ui.set_function("get_text_line_height_with_spacing", [] {
        return ui_ready() ? static_cast<double>(ImGui::GetTextLineHeightWithSpacing()) : 0.0;
    });
    ui.set_function("get_frame_height", [] {
        return ui_ready() ? static_cast<double>(ImGui::GetFrameHeight()) : 0.0;
    });
    ui.set_function("get_frame_height_with_spacing", [] {
        return ui_ready() ? static_cast<double>(ImGui::GetFrameHeightWithSpacing()) : 0.0;
    });
    ui.set_function("get_font_size", [] {
        return ui_ready() ? static_cast<double>(ImGui::GetFontSize()) : 0.0;
    });
    ui.set_function("calc_text_size", [](sol::object text, sol::optional<bool> hide_hash,
                                         sol::optional<double> wrap) {
        ImVec2 p = ui_ready()
                       ? ImGui::CalcTextSize(text.as<std::string>().c_str(), nullptr,
                                             hide_hash.value_or(true),
                                             static_cast<float>(wrap.value_or(-1)))
                       : ImVec2(0, 0);
        return std::make_tuple(static_cast<double>(p.x), static_cast<double>(p.y));
    });

    // -- style ---------------------------------------------------------------------
    // ui.push_style_color is defined by the Lua wrapper below (accepts a color
    // table or r,g,b,a numbers); it calls this impl.
    ui.set_function("_push_style_color", [](sol::object idx, sol::object r, sol::object g,
                                            sol::object b, sol::object a) {
        // internal: called by the Lua push_style_color wrapper
        if (!ui_ready()) return;
        ImGui::PushStyleColor(static_cast<ImGuiCol>(obj_int(idx)),
                              ImVec4(static_cast<float>(obj_num(r)),
                                     static_cast<float>(obj_num(g)),
                                     static_cast<float>(obj_num(b)),
                                     static_cast<float>(obj_num(a, 1))));
    });
    ui.set_function("pop_style_color", [](sol::optional<int> count) {
        if (ui_ready()) ImGui::PopStyleColor(count.value_or(1));
    });
    ui.set_function("push_style_var", [](sol::object idx, sol::object v) {
        if (!ui_ready()) return;
        ImGui::PushStyleVar(static_cast<ImGuiStyleVar>(obj_int(idx)),
                            static_cast<float>(obj_num(v)));
    });
    ui.set_function("push_style_var2", [](sol::object idx, sol::object x, sol::object y) {
        if (!ui_ready()) return;
        ImGui::PushStyleVar(static_cast<ImGuiStyleVar>(obj_int(idx)),
                            ImVec2(static_cast<float>(obj_num(x)),
                                   static_cast<float>(obj_num(y))));
    });
    ui.set_function("pop_style_var", [](sol::optional<int> count) {
        if (ui_ready()) ImGui::PopStyleVar(count.value_or(1));
    });

    // -- columns (legacy) -------------------------------------------------------------
    ui.set_function("columns", [](sol::optional<int> count, sol::optional<sol::object> id,
                                  sol::optional<bool> borders) {
        if (!ui_ready()) return;
        const char* sid = id && id->is<std::string>() ? id->as<std::string>().c_str() : nullptr;
        ImGui::Columns(count.value_or(1), sid, borders.value_or(true));
    });
    ui.set_function("next_column", [] { if (ui_ready()) ImGui::NextColumn(); });
    ui.set_function("set_column_width", [](sol::optional<int> col, double width) {
        if (ui_ready()) ImGui::SetColumnWidth(col.value_or(-1), static_cast<float>(width));
    });
    ui.set_function("get_columns_count", [] {
        return ui_ready() ? ImGui::GetColumnsCount() : 0;
    });

    // -- menus / popups / tooltips ----------------------------------------------------
    ui.set_function("begin_main_menu_bar", [] {
        return ui_ready() && ImGui::BeginMainMenuBar();
    });
    ui.set_function("end_main_menu_bar", [] {
        if (ui_ready()) ImGui::EndMainMenuBar();
    });
    ui.set_function("begin_menu", [](sol::object label, sol::optional<bool> enabled) {
        return ui_ready() && ImGui::BeginMenu(label.as<std::string>().c_str(),
                                              enabled.value_or(true));
    });
    ui.set_function("end_menu", [] { if (ui_ready()) ImGui::EndMenu(); });

    ui.set_function("open_popup", [](sol::object id) {
        if (ui_ready()) ImGui::OpenPopup(id.as<std::string>().c_str());
    });
    ui.set_function("open_popup_on_item_click", [](sol::object id,
                                                   sol::optional<int> popup_flags) {
        if (ui_ready()) ImGui::OpenPopupOnItemClick(
            id.as<std::string>().c_str(),
            static_cast<ImGuiPopupFlags>(popup_flags.value_or(1)));  // 1 = right mouse button
    });
    ui.set_function("begin_popup", [](sol::object id, sol::optional<int> flags) {
        return ui_ready() && ImGui::BeginPopup(id.as<std::string>().c_str(),
                                               static_cast<ImGuiWindowFlags>(flags.value_or(0)));
    });
    ui.set_function("end_popup", [] { if (ui_ready()) ImGui::EndPopup(); });
    ui.set_function("close_current_popup", [] {
        if (ui_ready()) ImGui::CloseCurrentPopup();
    });
    ui.set_function("is_popup_open", [](sol::object id, sol::optional<int> flags) {
        return ui_ready() && ImGui::IsPopupOpen(id.as<std::string>().c_str(),
                                                static_cast<ImGuiPopupFlags>(flags.value_or(0)));
    });

    ui.set_function("begin_tooltip", [] {
        return ui_ready() && ImGui::BeginTooltip();
    });
    ui.set_function("end_tooltip", [] { if (ui_ready()) ImGui::EndTooltip(); });
    ui.set_function("set_item_tooltip", [](sol::object s) {
        if (ui_ready()) ImGui::SetItemTooltip("%s", s.as<std::string>().c_str());
    });

    // -- tab bar -----------------------------------------------------------------------
    ui.set_function("begin_tab_bar", [](sol::object id, sol::optional<int> flags) {
        return ui_ready() && ImGui::BeginTabBar(id.as<std::string>().c_str(),
                                                static_cast<ImGuiTabBarFlags>(flags.value_or(0)));
    });
    ui.set_function("end_tab_bar", [] { if (ui_ready()) ImGui::EndTabBar(); });
    ui.set_function("begin_tab_item", [](sol::object label, sol::optional<int> flags) {
        return ui_ready() && ImGui::BeginTabItem(label.as<std::string>().c_str(), nullptr,
                                                 static_cast<ImGuiTabItemFlags>(flags.value_or(0)));
    });
    ui.set_function("end_tab_item", [] { if (ui_ready()) ImGui::EndTabItem(); });

    // -- tables (basic) -------------------------------------------------------------------
    ui.set_function("begin_table", [](sol::object id, sol::object columns,
                                      sol::optional<double> outer_w,
                                      sol::optional<double> outer_h,
                                      sol::optional<int> flags) {
        if (!ui_ready()) return false;
        return ImGui::BeginTable(id.as<std::string>().c_str(), obj_int(columns),
                                 static_cast<ImGuiTableFlags>(flags.value_or(0)),
                                 ImVec2(static_cast<float>(outer_w.value_or(0)),
                                        static_cast<float>(outer_h.value_or(0))));
    });
    ui.set_function("end_table", [] { if (ui_ready()) ImGui::EndTable(); });
    ui.set_function("table_next_row", [](sol::optional<int> flags,
                                         sol::optional<double> min_height) {
        if (ui_ready()) ImGui::TableNextRow(
            static_cast<ImGuiTableRowFlags>(flags.value_or(0)),
            static_cast<float>(min_height.value_or(0)));
    });
    ui.set_function("table_next_column", [] {
        if (ui_ready()) ImGui::TableNextColumn();
    });
    ui.set_function("table_set_column_index", [](sol::object col) {
        if (ui_ready()) ImGui::TableSetColumnIndex(obj_int(col));
    });
    ui.set_function("table_headers_row", [] {
        if (ui_ready()) ImGui::TableHeadersRow();
    });

    // -- io / clipboard ---------------------------------------------------------------------
    sol::table io = lua.create_table();
    io.set_function("delta_time", [] {
        return ui_ready() ? static_cast<double>(ImGui::GetIO().DeltaTime) : 0.0;
    });
    io.set_function("display_size", []() -> std::tuple<double, double> {
        ImVec2 p = ui_ready() ? ImGui::GetIO().DisplaySize : ImVec2(0, 0);
        return { p.x, p.y };
    });
    io.set_function("mouse_pos", []() -> std::tuple<double, double> {
        ImVec2 p = ui_ready() ? ImGui::GetIO().MousePos : ImVec2(0, 0);
        return { p.x, p.y };
    });
    io.set_function("mouse_delta", []() -> std::tuple<double, double> {
        ImVec2 p = ui_ready() ? ImGui::GetIO().MouseDelta : ImVec2(0, 0);
        return { p.x, p.y };
    });
    io.set_function("want_capture_mouse", [] {
        return ui_ready() && ImGui::GetIO().WantCaptureMouse;
    });
    io.set_function("want_capture_keyboard", [] {
        return ui_ready() && ImGui::GetIO().WantCaptureKeyboard;
    });
    io.set_function("want_text_input", [] {
        return ui_ready() && ImGui::GetIO().WantTextInput;
    });
    io.set_function("mouse_clicked", [](sol::optional<int> btn) {
        if (!ui_ready()) return false;
        int b = btn.value_or(0);
        if (b < 0 || b > 4) return false;
        return ImGui::GetIO().MouseClicked[b] != 0;
    });
    ui["io"] = io;

    ui.set_function("set_clipboard_text", [](sol::object s) {
        if (ui_ready()) ImGui::SetClipboardText(s.as<std::string>().c_str());
    });
    ui.set_function("get_clipboard_text", [] {
        return ui_ready() ? std::string(ImGui::GetClipboardText() ? ImGui::GetClipboardText() : "")
                          : std::string();
    });

    // -- constant tables ---------------------------------------------------------------
    sol::table key = lua.create_table();
    for (const auto& [name, k] : key_names())
        key[name] = static_cast<int>(k);
    ui["key"] = key;

    sol::table col = lua.create_table();
    col["text"] = ImGuiCol_Text;                    col["text_disabled"] = ImGuiCol_TextDisabled;
    col["text_link"] = ImGuiCol_TextLink;           col["text_selected_bg"] = ImGuiCol_TextSelectedBg;
    col["window_bg"] = ImGuiCol_WindowBg;           col["child_bg"] = ImGuiCol_ChildBg;
    col["popup_bg"] = ImGuiCol_PopupBg;             col["border"] = ImGuiCol_Border;
    col["border_shadow"] = ImGuiCol_BorderShadow;   col["frame_bg"] = ImGuiCol_FrameBg;
    col["frame_bg_hovered"] = ImGuiCol_FrameBgHovered;
    col["frame_bg_active"] = ImGuiCol_FrameBgActive;
    col["title_bg"] = ImGuiCol_TitleBg;             col["title_bg_active"] = ImGuiCol_TitleBgActive;
    col["title_bg_collapsed"] = ImGuiCol_TitleBgCollapsed;
    col["menu_bar_bg"] = ImGuiCol_MenuBarBg;        col["scrollbar_bg"] = ImGuiCol_ScrollbarBg;
    col["scrollbar_grab"] = ImGuiCol_ScrollbarGrab;
    col["scrollbar_grab_hovered"] = ImGuiCol_ScrollbarGrabHovered;
    col["scrollbar_grab_active"] = ImGuiCol_ScrollbarGrabActive;
    col["check_mark"] = ImGuiCol_CheckMark;         col["slider_grab"] = ImGuiCol_SliderGrab;
    col["slider_grab_active"] = ImGuiCol_SliderGrabActive;
    col["button"] = ImGuiCol_Button;                col["button_hovered"] = ImGuiCol_ButtonHovered;
    col["button_active"] = ImGuiCol_ButtonActive;   col["header"] = ImGuiCol_Header;
    col["header_hovered"] = ImGuiCol_HeaderHovered; col["header_active"] = ImGuiCol_HeaderActive;
    col["separator"] = ImGuiCol_Separator;          col["separator_hovered"] = ImGuiCol_SeparatorHovered;
    col["separator_active"] = ImGuiCol_SeparatorActive;
    col["resize_grip"] = ImGuiCol_ResizeGrip;       col["resize_grip_hovered"] = ImGuiCol_ResizeGripHovered;
    col["resize_grip_active"] = ImGuiCol_ResizeGripActive;
    col["tab"] = ImGuiCol_Tab;                      col["tab_hovered"] = ImGuiCol_TabHovered;
    col["tab_active"] = ImGuiCol_TabSelected;       col["tab_unfocused"] = ImGuiCol_TabDimmed;
    col["tab_unfocused_active"] = ImGuiCol_TabDimmedSelected;
    col["plot_lines"] = ImGuiCol_PlotLines;         col["plot_lines_hovered"] = ImGuiCol_PlotLinesHovered;
    col["plot_histogram"] = ImGuiCol_PlotHistogram; col["plot_histogram_hovered"] = ImGuiCol_PlotHistogramHovered;
    col["table_header_bg"] = ImGuiCol_TableHeaderBg;
    col["table_border_strong"] = ImGuiCol_TableBorderStrong;
    col["table_border_light"] = ImGuiCol_TableBorderLight;
    col["table_row_bg"] = ImGuiCol_TableRowBg;      col["table_row_bg_alt"] = ImGuiCol_TableRowBgAlt;
    col["drag_drop_target"] = ImGuiCol_DragDropTarget;
    col["nav_cursor"] = ImGuiCol_NavCursor;         col["nav_windowing_dim_bg"] = ImGuiCol_NavWindowingDimBg;
    col["nav_windowing_highlight"] = ImGuiCol_NavWindowingHighlight;
    col["modal_window_dim_bg"] = ImGuiCol_ModalWindowDimBg;
    col["dock_space_bg"] = ImGuiCol_DockingEmptyBg; col["dock_space_preview"] = ImGuiCol_DockingPreview;
    ui["col"] = col;

    sol::table sv = lua.create_table();
    sv["alpha"] = ImGuiStyleVar_Alpha;                    sv["disabled_alpha"] = ImGuiStyleVar_DisabledAlpha;
    sv["window_padding"] = ImGuiStyleVar_WindowPadding;   sv["window_rounding"] = ImGuiStyleVar_WindowRounding;
    sv["window_border_size"] = ImGuiStyleVar_WindowBorderSize;
    sv["window_min_size"] = ImGuiStyleVar_WindowMinSize; sv["window_title_align"] = ImGuiStyleVar_WindowTitleAlign;
    sv["child_rounding"] = ImGuiStyleVar_ChildRounding;   sv["child_border_size"] = ImGuiStyleVar_ChildBorderSize;
    sv["popup_rounding"] = ImGuiStyleVar_PopupRounding;   sv["popup_border_size"] = ImGuiStyleVar_PopupBorderSize;
    sv["frame_padding"] = ImGuiStyleVar_FramePadding;     sv["frame_rounding"] = ImGuiStyleVar_FrameRounding;
    sv["frame_border_size"] = ImGuiStyleVar_FrameBorderSize;
    sv["item_spacing"] = ImGuiStyleVar_ItemSpacing;       sv["item_inner_spacing"] = ImGuiStyleVar_ItemInnerSpacing;
    sv["cell_padding"] = ImGuiStyleVar_CellPadding;       sv["indent_spacing"] = ImGuiStyleVar_IndentSpacing;
    sv["scrollbar_size"] = ImGuiStyleVar_ScrollbarSize;   sv["scrollbar_rounding"] = ImGuiStyleVar_ScrollbarRounding;
    sv["scrollbar_padding"] = ImGuiStyleVar_ScrollbarPadding;
    sv["grab_min_size"] = ImGuiStyleVar_GrabMinSize;      sv["grab_rounding"] = ImGuiStyleVar_GrabRounding;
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
    ui["style_var"] = sv;

    sol::table wf = lua.create_table();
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
    wf["always_horizontal_scrollbar"] = ImGuiWindowFlags_AlwaysHorizontalScrollbar;
    wf["no_nav"] = ImGuiWindowFlags_NoNav;
    wf["no_decoration"] = ImGuiWindowFlags_NoDecoration;
    wf["no_docking"] = ImGuiWindowFlags_NoDocking;
    wf["unsaved_document"] = ImGuiWindowFlags_UnsavedDocument;
    wf["tooltip"] = ImGuiWindowFlags_Tooltip;
    wf["popup"] = ImGuiWindowFlags_Popup;
    wf["modal"] = ImGuiWindowFlags_Modal;
    ui["window_flags"] = wf;

    sol::table cf = lua.create_table();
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

    sol::table itf = lua.create_table();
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
    ui["input_text_flags"] = itf;

    sol::table cond = lua.create_table();
    cond["none"] = ImGuiCond_None;             cond["always"] = ImGuiCond_Always;
    cond["once"] = ImGuiCond_Once;             cond["first_use_ever"] = ImGuiCond_FirstUseEver;
    cond["appearing"] = ImGuiCond_Appearing;
    ui["cond"] = cond;

    sol::table dir = lua.create_table();
    dir["none"] = ImGuiDir_None;   dir["left"] = ImGuiDir_Left;
    dir["right"] = ImGuiDir_Right; dir["up"] = ImGuiDir_Up;
    dir["down"] = ImGuiDir_Down;
    ui["dir"] = dir;

    sol::table tnf = lua.create_table();
    tnf["leaf"] = ImGuiTreeNodeFlags_Leaf;        tnf["framed"] = ImGuiTreeNodeFlags_Framed;
    tnf["allow_item_overlap"] = ImGuiTreeNodeFlags_AllowItemOverlap;
    tnf["no_tree_push_on_open"] = ImGuiTreeNodeFlags_NoTreePushOnOpen;
    tnf["no_auto_open_on_log"] = ImGuiTreeNodeFlags_NoAutoOpenOnLog;
    tnf["default_open"] = ImGuiTreeNodeFlags_DefaultOpen;
    tnf["open_on_double_click"] = ImGuiTreeNodeFlags_OpenOnDoubleClick;
    tnf["open_on_arrow"] = ImGuiTreeNodeFlags_OpenOnArrow;
    tnf["leaf_flag"] = ImGuiTreeNodeFlags_Leaf;
    ui["tree_node_flags"] = tnf;

    // -- Lua-side convenience wrappers ---------------------------------------------
    // Formatting goes through string.format when extra args are given, so
    // literal '%' is safe when called as ui.text("100%") with no args.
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
    )LUA", sol::script_pass_on_error);
}

} // namespace wmtk_imgui_bind
