// console.cpp - ImGui overlay UI: DX9 device-state tracking, ImGui
// init/frame, and the console window (log view, TSC/Lua inputs with
// completion and tooltips). Called from wmtk.cpp's frame glue via the
// wmtk_imgui_* entry points declared in console.h

#include <cstdint>
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif

// clang-format off
#include <windows.h>
#include <shellapi.h>
// clang-format on

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include <d3d9.h>

#include <imgui.h>
#include <imgui_impl_dx9.h>
#include <imgui_impl_win32.h>
#include <imgui_internal.h>
#include <spdlog/sinks/ringbuffer_sink.h>
#include <spdlog/spdlog.h>

#define SOL_ALL_SAFETIES_ON 1
#define SOL_USING_CXX_LUA_JIT 1
#define SOL_EXCEPTIONS_SAFE_PROPAGATION 1
#define SOL_DEFAULT_PASS_ON_ERROR 1
#include <sol/sol.hpp>

#include "addr.h"
#include "lua/bind.h"
#include "lua/bind_impl.h"
#include "console.h"
#include "hooks/hooks.h"
#include "lua/lua_signatures.h"
#include "tsc_commands.h"

using std::string;

bool g_show_overlay = false;
bool g_imgui_ready = false;

// --- DX9 device-state tracking (kept from fmtk)

enum class WMTKDX9DeviceState : uint8_t {
  Unknown,
  Ready,
  Lost,
  Unavailable,
};

struct WMTKDX9StateTracker {
  WMTKDX9DeviceState last_state = WMTKDX9DeviceState::Unknown;
  bool imgui_device_objects_valid = false;
};

static WMTKDX9StateTracker g_dx9_state{};

static void update_imgui_cursor_policy() {
  if (ImGui::GetCurrentContext() == nullptr)
    return;

  ImGuiIO &io = ImGui::GetIO();
  // Let the game own the OS cursor and draw an ImGui cursor only when overlay
  // is open
  io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
  io.MouseDrawCursor = g_show_overlay;
}

static const char *dx9_device_state_to_string(WMTKDX9DeviceState state) {
  switch (state) {
  case WMTKDX9DeviceState::Ready:
    return "ready";
  case WMTKDX9DeviceState::Lost:
    return "lost";
  case WMTKDX9DeviceState::Unavailable:
    return "unavailable";
  case WMTKDX9DeviceState::Unknown:
  default:
    return "unknown";
  }
}

static WMTKDX9DeviceState get_dx9_device_state(HRESULT test_result,
                                               bool engine_device_lost) {
  if (engine_device_lost || test_result == D3DERR_DEVICELOST ||
      test_result == D3DERR_DEVICENOTRESET)
    return WMTKDX9DeviceState::Lost;
  if (test_result == D3D_OK)
    return WMTKDX9DeviceState::Ready;
  return WMTKDX9DeviceState::Unavailable;
}

static void update_dx9_imgui_device_state() {
  if (ImGui::GetCurrentContext() == nullptr)
    return;

  IDirect3DDevice9 *dev = static_cast<IDirect3DDevice9 *>(we::g_d3d_device);
  if (dev == nullptr) {
    if (g_dx9_state.last_state != WMTKDX9DeviceState::Unavailable) {
      SPDLOG_WARN("DX9 transition: {} -> {}",
                  dx9_device_state_to_string(g_dx9_state.last_state),
                  dx9_device_state_to_string(WMTKDX9DeviceState::Unavailable));
      g_dx9_state.last_state = WMTKDX9DeviceState::Unavailable;
    }
    if (g_dx9_state.imgui_device_objects_valid) {
      ImGui_ImplDX9_InvalidateDeviceObjects();
      g_dx9_state.imgui_device_objects_valid = false;
      SPDLOG_INFO("DX9 ImGui: invalidated device objects (device unavailable)");
    }
    return;
  }

  HRESULT test_result = dev->TestCooperativeLevel();
  if (we::g_device_lost && test_result == D3D_OK) {
    SPDLOG_WARN(
        "DX9: device_lost was set while device is ready; clearing stale flag");
    we::g_device_lost = false;
  }

  WMTKDX9DeviceState next_state =
      get_dx9_device_state(test_result, we::g_device_lost);
  if (next_state != g_dx9_state.last_state) {
    SPDLOG_DEBUG("DX9 transition: {} -> {} (TestCooperativeLevel=0x{:08X}, "
                 "device_lost={})",
                 dx9_device_state_to_string(g_dx9_state.last_state),
                 dx9_device_state_to_string(next_state),
                 static_cast<unsigned int>(test_result),
                 we::g_device_lost ? 1 : 0);
    g_dx9_state.last_state = next_state;
  }

  if (next_state == WMTKDX9DeviceState::Lost ||
      next_state == WMTKDX9DeviceState::Unavailable) {
    if (g_dx9_state.imgui_device_objects_valid) {
      ImGui_ImplDX9_InvalidateDeviceObjects();
      g_dx9_state.imgui_device_objects_valid = false;
      SPDLOG_INFO("DX9 ImGui: invalidated device objects");
    }
    return;
  }

  if (next_state == WMTKDX9DeviceState::Ready &&
      !g_dx9_state.imgui_device_objects_valid) {
    if (ImGui_ImplDX9_CreateDeviceObjects()) {
      g_dx9_state.imgui_device_objects_valid = true;
      SPDLOG_INFO("DX9 ImGui: recreated device objects");
    } else {
      SPDLOG_WARN("DX9 ImGui: failed to recreate device objects");
    }
  }
}

// --- ImGui init / frame (called from hooks.cpp)

void wmtk_imgui_init() {
  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO &io = ImGui::GetIO();
  // ini lives in .wmtk/conf with the other wmtk state (logs/snips/traces)
  CreateDirectoryA(".wmtk", nullptr);
  CreateDirectoryA(".wmtk\\conf", nullptr);
  io.IniFilename = ".wmtk\\conf\\imgui.ini";
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
  io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
  // Window moves from the title bar only: dragging on empty space (log
  // text is not an item) must reach drag-selection, not window move
  io.ConfigWindowsMoveFromTitleBarOnly = true;

  ImGui::StyleColorsDark();

  ImGui_ImplWin32_Init(we::g_hwnd);
  ImGui_ImplDX9_Init(static_cast<IDirect3DDevice9 *>(we::g_d3d_device));
  update_imgui_cursor_policy();
  g_dx9_state.last_state = WMTKDX9DeviceState::Unknown;
  g_dx9_state.imgui_device_objects_valid = true;
  update_dx9_imgui_device_state();
  g_imgui_ready = true;

  SPDLOG_INFO("wmtk: ImGui initialized");
}

// --- Console + overlay UI

static bool prefix_match_ci(const char *s, const string &prefix) {
  size_t i = 0;
  for (; i < prefix.size() && s[i]; ++i) {
    char a = s[i], b = prefix[i];
    if (a >= 'A' && a <= 'Z')
      a += 'a' - 'A';
    if (b >= 'A' && b <= 'Z')
      b += 'a' - 'A';
    if (a != b)
      return false;
  }
  return i == prefix.size();
}

// Capital letters of a command name ("PL" for PlayLevel): an all-caps
// typed token matches a command when it is a prefix of its capitals
static string tsc_initials(const char *name) {
  string s;
  for (; *name != '\0'; ++name)
    if (*name >= 'A' && *name <= 'Z')
      s.push_back(*name);
  return s;
}

static bool tsc_initials_match(const char *name, const string &word) {
  if (word.empty())
    return false;
  for (char ch : word)
    if (ch < 'A' || ch > 'Z')
      return false;
  return tsc_initials(name).starts_with(word);
}

static bool tsc_name_eq_ci(const char *name, const string &word) {
  return strlen(name) == word.size() && prefix_match_ci(name, word);
}

// Canonical spelling of a typed command token when it resolves
// unambiguously: exact, fully-spelled case-insensitive, or unique
// all-caps initials match. Empty when unknown or ambiguous
static string canonical_tsc_command(const string &word) {
  string found;
  for (const char *c : wmtk_tsc::kTscCommands) {
    if (strcmp(c, word.c_str()) == 0)
      return c;
    if (tsc_name_eq_ci(c, word)) {
      if (!found.empty())
        return string();
      found = c;
    }
  }
  if (!found.empty())
    return found;
  for (const char *c : wmtk_tsc::kTscCommands) {
    if (tsc_initials_match(c, word)) {
      if (!found.empty())
        return string();
      found = c;
    }
  }
  return found;
}

// Argument usage for the command named by the first token of a TSC input
// line (empty when the command is unknown or has no documented usage).
// Fully-spelled names match case-insensitively; all-caps tokens fall back
// to the first command whose capitals they prefix (PL -> PlayLevel).
// CSV placeholders are stored md-escaped (\\<...\\>); unescape for display
static string tsc_usage_for(const char *buf) {
  while (*buf == ' ' || *buf == '\t')
    ++buf;
  if (buf[0] == 'I' && buf[1] == '@')
    buf += 2;
  string tok;
  while (*buf != '\0' && *buf != ' ' && *buf != '\t')
    tok.push_back(*buf++);
  if (tok.empty())
    return string();
  const wmtk_tsc::TscCommandUsage *hit = nullptr;
  for (const auto &u : wmtk_tsc::kTscCommandUsages)
    if (tsc_name_eq_ci(u.name, tok)) {
      hit = &u;
      break;
    }
  if (hit == nullptr && tok.size() >= 2)
    for (const auto &u : wmtk_tsc::kTscCommandUsages)
      if (tsc_initials(u.name) == tok) {
        hit = &u;
        break;
      }
  if (hit == nullptr && tok.size() >= 2)
    for (const auto &u : wmtk_tsc::kTscCommandUsages)
      if (tsc_initials_match(u.name, tok)) {
        hit = &u;
        break;
      }
  if (hit == nullptr)
    return string();
  string out;
  for (size_t i = 0; hit->usage[i] != '\0'; ++i) {
    if (hit->usage[i] == '\\' &&
        (hit->usage[i + 1] == '<' || hit->usage[i + 1] == '>'))
      continue;
    out.push_back(hit->usage[i]);
  }
  return out;
}

// Signature (with argument types) for the function being typed in the
// Lua input, considering only the text before the cursor (len bytes): the
// callee of the innermost unclosed '(' (string literals skipped), else
// the trailing dotted name. A ')' after the cursor (e.g. tab-completed
// "()") does not hide it. Empty when nothing matches
static string lua_signature_for(const char *buf, size_t len) {
  const string s(buf, len);
  std::vector<size_t> stack;
  bool in_str = false;
  char quote = 0;
  for (size_t i = 0; i < s.size(); ++i) {
    const char c = s[i];
    if (in_str) {
      if (c == '\\')
        ++i;
      else if (c == quote)
        in_str = false;
      continue;
    }
    if (c == '"' || c == '\'') {
      in_str = true;
      quote = c;
    } else if (c == '(') {
      stack.push_back(i);
    } else if (c == ')' && !stack.empty()) {
      stack.pop_back();
    }
  }
  size_t callee_end;
  if (!stack.empty()) {
    callee_end = stack.back();
  } else {
    callee_end = s.size();
    while (callee_end > 0 &&
           (s[callee_end - 1] == ' ' || s[callee_end - 1] == '\t'))
      --callee_end;
    if (callee_end == 0 || s[callee_end - 1] == ')')
      return string();
  }
  while (callee_end > 0 &&
         (s[callee_end - 1] == ' ' || s[callee_end - 1] == '\t'))
    --callee_end;
  size_t begin = callee_end;
  while (begin > 0) {
    const char c = s[begin - 1];
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= '0' && c <= '9') || c == '_' || c == '.')
      --begin;
    else
      break;
  }
  if (begin == callee_end || s[callee_end - 1] == '.')
    return string();
  const string path = s.substr(begin, callee_end - begin);
  for (const auto &sg : wmtk_sig::kLuaSignatures)
    if (path == sg.name)
      return sg.signature;
  return string();
}

// Gates per-command TSC logging in lua_frame_tick (Options -> "Log TSC
// Commands"). File scope so the frame tick can see it
bool g_log_tsc_commands = false;

// One selectable line of console text: renders colored text, records its
// screen rect and text for mouse hit-testing, selection highlight and
// clipboard copy (selection state lives in the owner, e.g. Console)
struct SelectableText {
  ImVec2 rect_min = ImVec2(0, 0);
  ImVec2 rect_max = ImVec2(0, 0);
  string text;

  // sel_begin/sel_end: selected char range (byte indices), -1 = none
  void Draw(const char *begin, const char *end, const ImVec4 &color,
            int sel_begin, int sel_end) {
    const ImVec2 ts = ImGui::CalcTextSize(begin, end);
    rect_min = ImGui::GetCursorScreenPos();
    rect_max = ImVec2(rect_min.x + ts.x, rect_min.y + ts.y);
    text.assign(begin, end);
    if (sel_begin >= 0) {
      sel_begin = (std::min)(sel_begin, static_cast<int>(text.size()));
      sel_end = (std::min)(sel_end, static_cast<int>(text.size()));
      const float x0 =
          rect_min.x +
          ImGui::CalcTextSize(text.data(), text.data() + sel_begin).x;
      const float x1 =
          rect_min.x +
          ImGui::CalcTextSize(text.data(), text.data() + sel_end).x;
      if (x1 > x0)
        ImGui::GetWindowDrawList()->AddRectFilled(
            ImVec2(x0, rect_min.y), ImVec2(x1, rect_max.y),
            ImGui::GetColorU32(ImGuiCol_TextSelectedBg));
    }
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextUnformatted(begin, end);
    ImGui::PopStyleColor();
  }

  bool Contains(const ImVec2 &p) const {
    return p.x >= rect_min.x && p.x <= rect_max.x && p.y >= rect_min.y &&
           p.y <= rect_max.y;
  }

  // Byte index of the character nearest pixel x (InputText-style caret
  // placement, snapped down to a UTF-8 boundary)
  int CharIndexAtX(float x) const {
    const int n = static_cast<int>(text.size());
    if (x <= rect_min.x)
      return 0;
    if (x >= rect_max.x)
      return n;
    const float dx = x - rect_min.x;
    int lo = 0, hi = n;
    while (lo < hi) {
      const int mid = (lo + hi + 1) / 2;
      const float w = ImGui::CalcTextSize(text.data(), text.data() + mid).x;
      if (w <= dx)
        lo = mid;
      else
        hi = mid - 1;
    }
    int best = lo;
    if (lo < n) {
      const float w_lo = ImGui::CalcTextSize(text.data(), text.data() + lo).x;
      const float w_next =
          ImGui::CalcTextSize(text.data(), text.data() + lo + 1).x;
      if (w_next - dx < dx - w_lo)
        best = lo + 1;
    }
    while (best > 0 &&
           (static_cast<unsigned char>(text[static_cast<size_t>(best)]) &
            0xC0) == 0x80)
      --best;
    return best;
  }
};

// Character-range selection over rendered SelectableText lines: anchor
// and focus as (line, char) pairs into the owner's filtered visible list
struct TextSelection {
  int anchor_line = -1, anchor_char = 0;
  int focus_line = -1, focus_char = 0;
  bool dragging = false;

  void Clear() {
    anchor_line = focus_line = -1;
    anchor_char = focus_char = 0;
    dragging = false;
  }
  bool Active() const { return anchor_line >= 0; }
  bool Empty() const {
    return !Active() ||
           (anchor_line == focus_line && anchor_char == focus_char);
  }
  int LoLine() const { return (std::min)(anchor_line, focus_line); }
  int HiLine() const { return (std::max)(anchor_line, focus_line); }
  // First selected char index on a line (-1 when the line is unselected)
  int StartChar(int line) const {
    if (!Active() || line < LoLine() || line > HiLine())
      return -1;
    if (line == LoLine())
      return LoLine() == anchor_line ? anchor_char : focus_char;
    return 0;
  }
  int EndChar(int line, int text_len) const {
    if (!Active() || line < LoLine() || line > HiLine())
      return -1;
    if (line == HiLine())
      return HiLine() == anchor_line ? anchor_char : focus_char;
    return text_len;
  }
};

// One console text input (TSC or Lua): buffer, history, completion popup
// state/machine and tooltip rendering. Two instances live in Console
// (tsc_input kind 1, lua_input kind 2); completion gathering and submit
// behavior dispatch on CompletionKind / on_submit
struct ConsoleInput {
  char buf[2048] = {};
  ImVector<char *> History;
  int HistoryPos = -1; // -1: new line, 0..History.Size-1 browsing history
  int CompletionKind;  // 1 TSC, 2 Lua
  std::vector<string> CandidateStore;
  bool CompletionPopupOpen = false;
  int CompletionTarget = 0; // 1 TSC, 2 Lua
  int CompletionClicked = -1;
  int CompletionActiveIdx = -1;
  bool CompletionSelectionChanged = false;
  string CompletionPrefix;
  string CompletionSuffix;
  ImVec2 CompletionPos = ImVec2(0, 0);
  bool CompletionHasPos = false;
  bool CompletionRefocus = false;
  int CompletionCursorPos = -1; // desired buf cursor after function
                                // completion (-1 = none)
  ImGuiID LuaInputID = 0;       // item id of the Lua input (for cursor state)
  std::function<void(const char *)> on_submit;

  explicit ConsoleInput(int kind) : CompletionKind(kind) {}
  ~ConsoleInput() {
    for (int i = 0; i < History.Size; i++)
      ImGui::MemFree(History[i]);
  }

  void ClosePopup() {
    CompletionPopupOpen = false;
    CompletionClicked = -1;
    CompletionActiveIdx = -1;
    CompletionSelectionChanged = false;
    CompletionHasPos = false;
    CompletionRefocus = false;
  }

  static void Strtrim(char *s) {
    char *str_end = s + strlen(s);
    while (str_end > s && str_end[-1] == ' ')
      str_end--;
    *str_end = 0;
  }

  // Collect Lua global/table member names matching `word` (dotted path)
  void CollectLuaCandidates(const string &word) {
    CandidateStore.clear();
    string base;
    auto prefix = word;
    size_t dot = word.rfind('.');
    if (dot != string::npos) {
      base = word.substr(0, dot);
      prefix = word.substr(dot + 1);
    }
    sol::object scope = theLua().globals();
    if (!base.empty()) {
      size_t pos = 0;
      while (true) {
        size_t d = base.find('.', pos);
        auto seg = base.substr(pos, d == string::npos ? d : d - pos);
        if (!scope.is<sol::table>())
          return;
        scope = scope.as<sol::table>()[seg.c_str()];
        if (!scope.valid() || scope.get_type() == sol::type::nil)
          return;
        if (d == string::npos)
          break;
        pos = d + 1;
      }
    }
    if (!scope.is<sol::table>())
      return;
    auto t = scope.as<sol::table>();
    for (auto &kv : t) {
      if (!kv.first.is<string>())
        continue;
      auto key = kv.first.as<string>();
      if (!prefix_match_ci(key.c_str(), prefix))
        continue;
      if (base.empty()) {
        CandidateStore.push_back(key);
      } else {
        string full = base;
        full += '.';
        full.append(key);
        CandidateStore.push_back(std::move(full));
      }
    }
  }

  // Resolve a dotted Lua name against the globals (invalid object on miss)
  sol::object LuaResolveName(const string &name) {
    sol::object scope = theLua().globals();
    size_t pos = 0;
    while (true) {
      size_t d = name.find('.', pos);
      auto seg = name.substr(pos, d == string::npos ? d : d - pos);
      if (!scope.is<sol::table>())
        return sol::object();
      scope = scope.as<sol::table>()[seg.c_str()];
      if (!scope.valid() || scope.get_type() == sol::type::nil)
        return sol::object();
      if (d == string::npos)
        return scope;
      pos = d + 1;
    }
  }

  // Completion suffix decides: table -> ".", function -> "()", else " "
  bool LuaNameIsTable(const string &name) {
    auto o = LuaResolveName(name);
    return o.valid() && o.is<sol::table>();
  }

  bool LuaNameIsFunction(const string &name) {
    auto o = LuaResolveName(name);
    return o.valid() && o.is<sol::function>();
  }

  void ApplyCompletionCandidate(int idx) {
    if (idx < 0 || idx >= static_cast<int>(CandidateStore.size()))
      return;
    const auto &cand = CandidateStore[idx];
    const char *sep = " ";
    CompletionCursorPos = -1;
    if (CompletionKind == 2 && LuaNameIsFunction(cand)) {
      // Function: append "()" and park the cursor between the parens
      // (applied in Draw() via the InputText reload-selection machinery)
      sep = "()";
      CompletionCursorPos =
          static_cast<int>(CompletionPrefix.size() + cand.size()) + 1;
    } else if (CompletionKind == 2 && LuaNameIsTable(cand)) {
      sep = ".";
    }
    const auto text = CompletionPrefix + cand + sep + CompletionSuffix;
    char *dst = buf;
    const size_t cap = sizeof(buf);
    strncpy(dst, text.c_str(), cap - 1);
    dst[cap - 1] = '\0';
    CompletionPopupOpen = false;
    CompletionClicked = -1;
    CompletionActiveIdx = -1;
    CompletionSelectionChanged = false;
    CompletionHasPos = false;
    CompletionRefocus = true;
  }

  string GatherCompletionCandidates(const char *buf_begin,
                                    const char *word_start,
                                    const char *word_end) {
    CandidateStore.clear();
    auto word = string(word_start, word_end);
    if (CompletionKind == 1) {
      // TSC: only complete the first word (command name). Matching tiers:
      // exact, fully-spelled case-insensitive, all-caps initials exact
      // (PL -> PlayLevel), case-sensitive prefix, all-caps initials
      // prefix, case-insensitive prefix
      if (word_start == buf_begin) {
        struct Tiered {
          int tier;
          const char *name;
        };
        std::vector<Tiered> tiered;
        for (const char *c : wmtk_tsc::kTscCommands) {
          int tier = -1;
          if (strcmp(c, word.c_str()) == 0)
            tier = 0;
          else if (tsc_name_eq_ci(c, word))
            tier = 1;
          else if (word.size() >= 2 && tsc_initials(c) == word)
            tier = 2;
          else if (strncmp(c, word.c_str(), word.size()) == 0)
            tier = 3;
          else if (word.size() >= 2 && tsc_initials_match(c, word))
            tier = 4;
          else if (prefix_match_ci(c, word))
            tier = 5;
          if (tier >= 0)
            tiered.push_back({tier, c});
        }
        std::stable_sort(
            tiered.begin(), tiered.end(),
            [](const Tiered &a, const Tiered &b) { return a.tier < b.tier; });
        for (const auto &t : tiered)
          CandidateStore.push_back(t.name);
      }
    } else if (CompletionKind == 2) {
      try {
        CollectLuaCandidates(word);
      } catch (const sol::error &e) {
        SPDLOG_DEBUG("wmtk: Lua completion collect failed: {}", e.what());
      }
    }
    return word;
  }

  // Rebuilds the completion popup for the word at the cursor. Called on
  // every edit (auto-show while typing; no preselection unless asked, so
  // Enter still executes the line as typed). An empty word closes the
  // popup - on an empty line it only appears via the Tab callback
  void RefreshCompletionPopup(ImGuiInputTextCallbackData *data,
                              bool preselect) {
    const char *word_end = data->Buf + data->CursorPos;
    const char *word_start = word_end;
    while (word_start > data->Buf) {
      const char c = word_start[-1];
      if (c == ' ' || c == '\t' || c == ',' || c == ';')
        break;
      word_start--;
    }
    if (word_start == word_end) {
      CompletionPopupOpen = false;
      CompletionClicked = -1;
      CompletionActiveIdx = -1;
      CompletionSelectionChanged = false;
      CompletionHasPos = false;
      CompletionRefocus = false;
      return;
    }
    GatherCompletionCandidates(data->Buf, word_start, word_end);
    if (CandidateStore.empty()) {
      CompletionPopupOpen = false;
      CompletionClicked = -1;
      CompletionActiveIdx = -1;
      CompletionSelectionChanged = false;
      CompletionHasPos = false;
      CompletionRefocus = false;
      return;
    }
    CompletionPrefix.assign(data->Buf,
                            static_cast<size_t>(word_start - data->Buf));
    CompletionSuffix.assign(
        word_end,
        static_cast<size_t>(data->BufTextLen - (word_end - data->Buf)));
    CompletionTarget = CompletionKind;
    CompletionClicked = -1;
    CompletionActiveIdx = preselect ? 0 : -1;
    CompletionSelectionChanged = false;
    CompletionPopupOpen = true;
    CompletionHasPos = false;
  }

  void AddToHistory(const char *command_line) {
    // Insert into history. First find match and delete it so it can be pushed
    // to the back
    HistoryPos = -1;
    for (int i = History.Size - 1; i >= 0; i--)
      if (_stricmp(History[i], command_line) == 0) {
        ImGui::MemFree(History[i]);
        History.erase(History.begin() + i);
        break;
      }
    History.push_back(_strdup(command_line));
  }

  static int TextEditCallbackStub(ImGuiInputTextCallbackData *data) {
    ConsoleInput *input = (ConsoleInput *)data->UserData;
    return input->TextEditCallback(data);
  }

  int TextEditCallback(ImGuiInputTextCallbackData *data) {
    switch (data->EventFlag) {
    case ImGuiInputTextFlags_CallbackEdit:
      // Show/update the completion list on any edit (no preselection:
      // Enter executes as typed unless the user navigated or pressed Tab)
      RefreshCompletionPopup(data, false);
      break;
    case ImGuiInputTextFlags_CallbackCompletion: {
      const char *word_end = data->Buf + data->CursorPos;
      const char *word_start = word_end;
      while (word_start > data->Buf) {
        const char c = word_start[-1];
        if (c == ' ' || c == '\t' || c == ',' || c == ';')
          break;
        word_start--;
      }

      if (CompletionPopupOpen && CompletionTarget == CompletionKind &&
          CompletionActiveIdx >= 0 &&
          CompletionActiveIdx < static_cast<int>(CandidateStore.size())) {
        const auto &cand = CandidateStore[CompletionActiveIdx];
        data->DeleteChars((int)(word_start - data->Buf),
                          (int)(word_end - word_start));
        data->InsertChars(data->CursorPos, cand.c_str());
        const bool is_fn = CompletionKind == 2 && LuaNameIsFunction(cand);
        const bool is_table =
            !is_fn && CompletionKind == 2 && LuaNameIsTable(cand);
        data->InsertChars(data->CursorPos,
                          is_fn ? "()" : (is_table ? "." : " "));
        if (is_fn) {
          // Cursor sits after ')': step back between the parens
          data->CursorPos -= 1;
          data->SelectionStart = data->SelectionEnd = data->CursorPos;
        }
        CompletionPopupOpen = false;
        CompletionClicked = -1;
        CompletionActiveIdx = -1;
        CompletionSelectionChanged = false;
        CompletionHasPos = false;
        CompletionRefocus = false;
        break;
      }

      CompletionPopupOpen = false;
      CompletionHasPos = false;
      CompletionRefocus = false;
      auto word_str =
          GatherCompletionCandidates(data->Buf, word_start, word_end);

      ImVector<const char *> candidates;
      for (const auto &s : CandidateStore)
        candidates.push_back(s.c_str());

      if (candidates.Size == 0) {
        SPDLOG_INFO("No match for \"{}\"!\n",
                    std::string_view(word_start, word_end - word_start));
      } else if (candidates.Size == 1) {
        data->DeleteChars((int)(word_start - data->Buf),
                          (int)(word_end - word_start));
        data->InsertChars(data->CursorPos, candidates[0]);
        // Lua: functions get "()" (cursor between parens), tables get "." so
        // completion can descend, everything else gets " "
        bool is_fn = CompletionKind == 2 && LuaNameIsFunction(candidates[0]);
        bool is_table =
            !is_fn && CompletionKind == 2 && LuaNameIsTable(candidates[0]);
        data->InsertChars(data->CursorPos,
                          is_fn ? "()" : (is_table ? "." : " "));
        if (is_fn) {
          data->CursorPos -= 1;
          data->SelectionStart = data->SelectionEnd = data->CursorPos;
        }
      } else {
        CompletionPrefix.assign(data->Buf,
                                static_cast<size_t>(word_start - data->Buf));
        CompletionSuffix.assign(
            word_end,
            static_cast<size_t>(data->BufTextLen - (word_end - data->Buf)));
        CompletionTarget = CompletionKind;
        CompletionClicked = -1;
        CompletionActiveIdx = word_str.empty() ? -1 : 0;
        CompletionSelectionChanged = false;
        CompletionPopupOpen = true;

        int match_len = (int)(word_end - word_start);
        for (;;) {
          int c = 0;
          bool all_candidates_matches = true;
          for (int i = 0; i < candidates.Size && all_candidates_matches; i++)
            if (i == 0)
              c = toupper(candidates[i][match_len]);
            else if (c == 0 || c != toupper(candidates[i][match_len]))
              all_candidates_matches = false;
          if (!all_candidates_matches)
            break;
          match_len++;
        }

        if (match_len > 0) {
          data->DeleteChars((int)(word_start - data->Buf),
                            (int)(word_end - word_start));
          data->InsertChars(data->CursorPos, candidates[0],
                            candidates[0] + match_len);
        }
      }

      break;
    }
    case ImGuiInputTextFlags_CallbackHistory: {
      if (CompletionPopupOpen && CompletionTarget == CompletionKind) {
        const int count = static_cast<int>(CandidateStore.size());
        if (count > 0) {
          if (CompletionActiveIdx < 0)
            CompletionActiveIdx =
                (data->EventKey == ImGuiKey_DownArrow) ? 0 : count - 1;
          else if (data->EventKey == ImGuiKey_UpArrow)
            CompletionActiveIdx = (CompletionActiveIdx - 1 + count) % count;
          else if (data->EventKey == ImGuiKey_DownArrow)
            CompletionActiveIdx = (CompletionActiveIdx + 1) % count;
          CompletionSelectionChanged = true;
        }
        break;
      }
      const int prev_history_pos = HistoryPos;
      if (data->EventKey == ImGuiKey_UpArrow) {
        if (HistoryPos == -1)
          HistoryPos = History.Size - 1;
        else if (HistoryPos > 0)
          HistoryPos--;
      } else if (data->EventKey == ImGuiKey_DownArrow) {
        if (HistoryPos != -1)
          if (++HistoryPos >= History.Size)
            HistoryPos = -1;
      }

      if (prev_history_pos != HistoryPos) {
        const char *history_str = (HistoryPos >= 0) ? History[HistoryPos] : "";
        data->DeleteChars(0, data->BufTextLen);
        data->InsertChars(0, history_str);
      }
    }
    default:
      break;
    }
    return 0;
  }
  // Tooltip text for the current contents (TSC usage / Lua signature),
  // anchored below the input line by DrawInput
  string TooltipText() {
    if (CompletionKind == 1)
      return tsc_usage_for(buf);
    size_t cur = strlen(buf);
    if (ImGuiInputTextState *st = ImGui::GetInputTextState(LuaInputID))
      cur = static_cast<size_t>(
          (std::min)(st->GetCursorPos(), static_cast<int>(strlen(buf))));
    return lua_signature_for(buf, cur);
  }

  // Renders the input row: editing, completion, Enter-to-submit (via
  // on_submit) and the argument tooltip. default_focus: SetItemDefaultFocus
  // after the item (TSC input only, preserves initial focus there)
  void DrawInput(const char *label, bool default_focus) {
    ImGuiInputTextFlags flags = ImGuiInputTextFlags_EnterReturnsTrue |
                                ImGuiInputTextFlags_CallbackCompletion |
                                ImGuiInputTextFlags_CallbackHistory |
                                ImGuiInputTextFlags_CallbackEdit;
    if (CompletionKind == 1)
      flags |= ImGuiInputTextFlags_EscapeClearsAll;
    bool reclaim_focus = false;
    if (ImGui::InputText(label, buf, IM_ARRAYSIZE(buf), flags,
                         &TextEditCallbackStub, (void *)this)) {
      if (!ImGui::IsKeyPressed(ImGuiKey_Escape) && CompletionPopupOpen &&
          CompletionActiveIdx >= 0) {
        ApplyCompletionCandidate(CompletionActiveIdx);
      } else {
        ClosePopup();
        Strtrim(buf);
        if (buf[0])
          on_submit(buf);
        buf[0] = '\0';
      }
      reclaim_focus = true;
    }
    LuaInputID = ImGui::GetItemID();
    if (CompletionCursorPos >= 0) {
      // A function completion was applied to the buffer directly: place the
      // cursor between its parentheses on the next InputText reload
      if (ImGuiInputTextState *st = ImGui::GetInputTextState(LuaInputID)) {
        const int pos =
            (std::min)(CompletionCursorPos, static_cast<int>(strlen(buf)));
        st->WantReloadUserBuf = true;
        st->ReloadSelectionStart = st->ReloadSelectionEnd = pos;
      }
      CompletionCursorPos = -1;
    }
    if (CompletionPopupOpen) {
      CompletionPos =
          ImVec2(ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y);
      CompletionHasPos = true;
    }
    if (CompletionRefocus) {
      reclaim_focus = true;
      CompletionRefocus = false;
    }
    if (default_focus)
      ImGui::SetItemDefaultFocus();
    if (reclaim_focus)
      ImGui::SetKeyboardFocusHere(-1); // Auto focus previous widget

    // Argument tooltip, anchored below the input line (not at the cursor);
    // suppressed while the completion popup covers that spot
    const string tip = TooltipText();
    if (!tip.empty() && !CompletionPopupOpen &&
        (ImGui::IsItemHovered() || ImGui::IsItemActive())) {
      ImGui::SetNextWindowPos(
          ImVec2(ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y + 2));
      ImGui::BeginTooltip();
      ImGui::TextUnformatted(tip.c_str());
      ImGui::EndTooltip();
    }
  }
};

struct Console {
  ConsoleInput tsc_input{1};
  ConsoleInput lua_input{2};
  ImGuiTextFilter Filter;
  bool AutoScroll;
  bool ScrollToBottom;
  int LogLevel = spdlog::level::info; // spdlog::level::level_enum value
  int ScrollbackSize = 8192; // ringbuffer capacity, lines (Options slider)
  TextSelection LogSel;      // char-range selection over the rendered log lines
  string LogSelFilter;       // filter text the selection indices belong to

  Console() {
    // No ClearLog() here: lines logged before the console existed (e.g.
    // during init, before "Welcome to wmtk!") must stay visible
    tsc_input.on_submit = [this](const char *s) { ExecCommand(s); };
    lua_input.on_submit = [this](const char *s) { RunLuaLine(s); };

    AutoScroll = true;
    ScrollToBottom = false;
    SPDLOG_INFO("wmtk loaded!");
  }
  ~Console() { ClearLog(); }

  void ClearLog() {
    LogSel.Clear();
    // Log lines live only in the ringbuffer sink (index 2, rendered from
    // last_raw() each frame) and it has no clear API - swap in a fresh one
    if (auto logger = spdlog::get("wmtk_logger")) {
      auto &sinks = logger->sinks();
      if (sinks.size() > 2) {
        auto fresh = std::make_shared<spdlog::sinks::ringbuffer_sink_mt>(
            static_cast<size_t>(ScrollbackSize));
        fresh->set_level(spdlog::level::trace);
        sinks[2] = fresh;
      }
    }
  }

  // Resize the ringbuffer sink (index 2): capacity is fixed at
  // construction, so swap in a fresh sink and replay the retained lines
  // (the ring keeps the newest `lines` of them). Selection indices can
  // shift when shrinking, so clear the selection
  void SetScrollbackSize(int lines) {
    ScrollbackSize = lines;
    LogSel.Clear();
    auto logger = spdlog::get("wmtk_logger");
    if (logger == nullptr || logger->sinks().size() <= 2)
      return;
    auto fresh = std::make_shared<spdlog::sinks::ringbuffer_sink_mt>(
        static_cast<size_t>(lines));
    fresh->set_level(spdlog::level::trace);
    if (auto *old = dynamic_cast<spdlog::sinks::ringbuffer_sink_mt *>(
            logger->sinks()[2].get()))
      for (const auto &msg : old->last_raw())
        fresh->log(msg);
    logger->sinks()[2] = fresh;
  }

  void Draw() {
    ImGui::SetNextWindowSize(ImVec2(540, 620), ImGuiCond_FirstUseEver);
    ImGui::Begin("wmtk");

    if (ImGui::Button("Clear")) {
      ClearLog();
    }
    ImGui::SameLine();
    bool copy_to_clipboard = ImGui::Button("Copy");

    // Options combo, right-aligned in the window (preview "Options" plus
    // the combo arrow); popup below it with right edges aligned. Combo
    // popup content is arbitrary widgets, not just selectables
    const float options_w = ImGui::CalcTextSize("Options").x +
                            ImGui::GetStyle().FramePadding.x * 2.0f +
                            ImGui::GetFrameHeight();
    ImGui::SameLine();
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() - options_w -
                         ImGui::GetStyle().WindowPadding.x);
    ImGui::SetNextItemWidth(options_w);
    ImGui::SetNextItemShortcut(ImGuiMod_Ctrl | ImGuiKey_O,
                               ImGuiInputFlags_Tooltip);
    const ImVec2 combo_min = ImGui::GetCursorScreenPos();
    ImGui::SetNextWindowPos(
        ImVec2(combo_min.x + options_w, combo_min.y + ImGui::GetFrameHeight()),
        ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    if (ImGui::BeginCombo("##Options", "Options")) {
      ImGui::Checkbox("Auto-scroll", &AutoScroll);
      ImGui::Checkbox("Log TSC Commands", &g_log_tsc_commands);
      {
        bool consume = wmtk_hooks::consume_input();
        if (ImGui::Checkbox("Consume Input", &consume))
          wmtk_hooks::set_consume_input(consume);
      }
      static const char *kLogLevelNames[] = {
          "trace", "debug", "info", "warn", "err", "critical", "off"};
      ImGui::Text("Log level");
      ImGui::SetNextItemWidth(180.0f);
      if (ImGui::SliderInt("##LogLevel", &LogLevel, 0, 6,
                           kLogLevelNames[LogLevel],
                           ImGuiSliderFlags_AlwaysClamp)) {
        if (auto logger = spdlog::get("wmtk_logger")) {
          // Per-sink levels only: logger stays trace, ringbuffer (index
          // 2) always captures, file sink (index 1) always debug+; only
          // the console sink (index 0) follows the slider, and the view
          // filters at render
          const auto lvl = static_cast<spdlog::level::level_enum>(LogLevel);
          if (!logger->sinks().empty())
            logger->sinks()[0]->set_level(lvl);
        }
      }
      ImGui::Text("Scrollback");
      ImGui::SetNextItemWidth(180.0f);
      ImGui::SliderInt("##Scrollback", &ScrollbackSize, 256, 32768, "%d lines",
                       ImGuiSliderFlags_AlwaysClamp |
                           ImGuiSliderFlags_Logarithmic);
      if (ImGui::IsItemDeactivatedAfterEdit())
        SetScrollbackSize(ScrollbackSize);
      // ImGui::SameLine();
      // ImGui::TextUnformatted(kLogLevelNames[LogLevel]);
      ImGui::EndCombo();
    }

    ImGui::Separator();

    ImGui::SameLine();
    Filter.Draw("Filter (\"incl,-excl\") (\"error\")", 180);
    ImGui::Separator();

    // Reserve enough left-over height for 1 separator + 1 input text
    const float footer_height_to_reserve =
        2 *
        (ImGui::GetStyle().ItemSpacing.y + ImGui::GetFrameHeightWithSpacing());
    if (ImGui::BeginChild("ScrollingRegion",
                          ImVec2(0, -footer_height_to_reserve),
                          ImGuiChildFlags_NavFlattened,
                          ImGuiWindowFlags_HorizontalScrollbar)) {
      if (ImGui::BeginPopupContextWindow()) {
        if (ImGui::Selectable("Clear"))
          ClearLog();
        ImGui::EndPopup();
      }

      ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                          ImVec2(4, 1)); // Tighten spacing
      if (copy_to_clipboard)
        ImGui::LogToClipboard();
      auto ring = dynamic_cast<spdlog::sinks::ringbuffer_sink_mt *>(
          spdlog::get("wmtk_logger")
              ? spdlog::get("wmtk_logger")->sinks().at(2).get()
              : nullptr);
      std::vector<spdlog::details::log_msg_buffer> items;
      if (ring != nullptr)
        items = ring->last_raw();

      // Character-range drag selection over the rendered log lines
      // (Ctrl+C copies below). Indices are into the filtered visible
      // lines rendered this frame
      if (LogSelFilter != Filter.InputBuf) {
        LogSelFilter = Filter.InputBuf;
        LogSel.Clear();
      }
      std::vector<SelectableText> lines;
      int vis_idx = 0;
      for (const auto &item : items) {
        if (item.level < LogLevel)
          continue; // display-level filter (ringbuffer holds everything)
        if (!Filter.PassFilter(item.payload.begin(), item.payload.end()))
          continue;

        ImVec4 color;
        switch (item.level) {
        case spdlog::level::trace:
          color = ImVec4(0.6f, 0.6f, 0.7f, 1.0f);
          break;
        case spdlog::level::debug:
          color = ImVec4(0.9f, 0.86f, 0.8f, 1.0f);
          break;
        case spdlog::level::info:
          color = ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
          break;
        case spdlog::level::warn:
          color = ImVec4(1.0f, 0.85f, 0.2f, 1.0f);
          break;
        case spdlog::level::err:
          color = ImVec4(8.0f, 0.4f, 0.4f, 1.0f);
          break;
        case spdlog::level::critical:
          color = ImVec4(1.0f, 0.4f, 0.4f, 1.0f);
          break;
        case spdlog::level::off:
        default:
          continue;
        }
        SelectableText line;
        const int sc0 = LogSel.StartChar(vis_idx);
        const int sc1 =
            LogSel.EndChar(vis_idx, static_cast<int>(item.payload.size()));
        line.Draw(item.payload.begin(), item.payload.end(), color, sc0, sc1);
        lines.push_back(std::move(line));
        ++vis_idx;
      }
      {
        const int nlines = static_cast<int>(lines.size());
        if (LogSel.anchor_line >= nlines)
          LogSel.Clear();
        if (ImGui::IsWindowHovered()) {
          const ImVec2 mp = ImGui::GetMousePos();
          int hover_idx = -1, hover_char = 0;
          for (int i = 0; i < nlines; ++i) {
            const SelectableText &ln = lines[static_cast<size_t>(i)];
            if (ln.Contains(mp)) {
              hover_idx = i;
              hover_char = ln.CharIndexAtX(mp.x);
              break;
            }
          }
          const auto word_char = [](char c) {
            return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                   (c >= '0' && c <= '9') || c == '_';
          };
          if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
              hover_idx >= 0) {
            // Select the word at the cursor (like InputText)
            const string &t = lines[static_cast<size_t>(hover_idx)].text;
            int b = hover_char, e = hover_char;
            while (b > 0 && word_char(t[static_cast<size_t>(b - 1)]))
              --b;
            while (e < static_cast<int>(t.size()) &&
                   word_char(t[static_cast<size_t>(e)]))
              ++e;
            LogSel.anchor_line = LogSel.focus_line = hover_idx;
            LogSel.anchor_char = b;
            LogSel.focus_char = e;
            LogSel.dragging = false;
          } else if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            LogSel.anchor_line = LogSel.focus_line = hover_idx;
            LogSel.anchor_char = LogSel.focus_char = hover_char;
            LogSel.dragging = hover_idx >= 0;
          } else if (LogSel.dragging &&
                     ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            if (hover_idx >= 0) {
              LogSel.focus_line = hover_idx;
              LogSel.focus_char = hover_char;
            } else if (nlines > 0) {
              // Dragged past the first/last line: clamp to its edge
              if (mp.y < lines.front().rect_min.y) {
                LogSel.focus_line = 0;
                LogSel.focus_char = 0;
              } else if (mp.y > lines.back().rect_max.y) {
                LogSel.focus_line = nlines - 1;
                LogSel.focus_char = static_cast<int>(lines.back().text.size());
              }
            }
          }
          if (ImGui::IsMouseReleased(ImGuiMouseButton_Left))
            LogSel.dragging = false;
        }
        if (LogSel.Active() && !LogSel.Empty() && ImGui::GetIO().KeyCtrl &&
            ImGui::IsKeyPressed(ImGuiKey_C)) {
          const int lo = (std::max)(0, LogSel.LoLine());
          const int hi = (std::min)(nlines - 1, LogSel.HiLine());
          string out;
          for (int i = lo; i <= hi; ++i) {
            const string &t = lines[static_cast<size_t>(i)].text;
            const int b = LogSel.StartChar(i);
            const int e = LogSel.EndChar(i, static_cast<int>(t.size()));
            if (b < 0)
              continue;
            out += t.substr(static_cast<size_t>(b), static_cast<size_t>(e - b));
            if (i < hi)
              out += '\n';
          }
          if (!out.empty())
            ImGui::SetClipboardText(out.c_str());
        }
      }
      if (copy_to_clipboard)
        ImGui::LogFinish();

      // Keep up at the bottom of the scroll region if we were already at the
      // bottom at the beginning of the frame
      if (ScrollToBottom ||
          (AutoScroll && ImGui::GetScrollY() >= ImGui::GetScrollMaxY()))
        ImGui::SetScrollHereY(1.0f);
      ScrollToBottom = false;

      ImGui::PopStyleVar();
    }
    ImGui::EndChild();
    ImGui::Separator();

    tsc_input.DrawInput("TSC", true);
    lua_input.DrawInput("Lua", false);

    ImGui::End();

    if ((tsc_input.CompletionPopupOpen || lua_input.CompletionPopupOpen) &&
        (ImGui::IsKeyPressed(ImGuiKey_Backspace) ||
         ImGui::IsKeyPressed(ImGuiKey_Delete) ||
         ImGui::IsKeyPressed(ImGuiKey_Escape))) {
      if (tsc_input.CompletionPopupOpen)
        tsc_input.ClosePopup();
      else
        lua_input.ClosePopup();
    }

    ConsoleInput *popup_owner = tsc_input.CompletionPopupOpen   ? &tsc_input
                                : lua_input.CompletionPopupOpen ? &lua_input
                                                                : nullptr;
    if (popup_owner != nullptr && popup_owner->CompletionHasPos &&
        !popup_owner->CandidateStore.empty()) {
      ImGuiWindowFlags popup_flags =
          ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
          ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
          ImGuiWindowFlags_NoNavInputs | ImGuiWindowFlags_NoFocusOnAppearing |
          ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoDocking;
      ImGui::SetNextWindowPos(popup_owner->CompletionPos);
      const float line_h = ImGui::GetTextLineHeightWithSpacing();
      const int shown =
          popup_owner->CandidateStore.size() > 8
              ? 8
              : static_cast<int>(popup_owner->CandidateStore.size());
      ImGui::SetNextWindowSize(
          ImVec2(320.0f, line_h * static_cast<float>(shown) +
                             ImGui::GetStyle().WindowPadding.y * 2.0f));
      if (ImGui::Begin("##wmtk_completion", nullptr, popup_flags)) {
        if (ImGuiWindow *popup_window = ImGui::GetCurrentWindow())
          ImGui::BringWindowToDisplayFront(popup_window);
        if (popup_owner->CompletionActiveIdx >=
            static_cast<int>(popup_owner->CandidateStore.size()))
          popup_owner->CompletionActiveIdx =
              static_cast<int>(popup_owner->CandidateStore.size()) - 1;
        for (int i = 0;
             i < static_cast<int>(popup_owner->CandidateStore.size()); i++) {
          const bool active = (i == popup_owner->CompletionActiveIdx);
          if (ImGui::Selectable(popup_owner->CandidateStore[i].c_str(), active))
            popup_owner->CompletionClicked = i;
          if (active && popup_owner->CompletionSelectionChanged) {
            ImGui::SetScrollHereY(0.5f);
            popup_owner->CompletionSelectionChanged = false;
          }
        }
      }
      ImGui::End();
      if (popup_owner->CompletionClicked >= 0)
        popup_owner->ApplyCompletionCandidate(popup_owner->CompletionClicked);
    }
  }

  // Runs one Lua line from the Lua input (prints non-nil results to the log)
  void RunLuaLine(const char *s) {
    SPDLOG_INFO("# {}", s);
    lua_input.AddToHistory(s);
    sol::state &lua = theLua();
    auto result = lua.safe_script(s);
    if (!result.valid()) {
      sol::error err = result;
      SPDLOG_ERROR(err.what());
    } else {
      // Print each non-nil return value (function calls /
      // expressions); statements simply yield nothing
      for (auto obj : result) {
        if (obj.get_type() == sol::type::nil)
          continue;
        sol::object ts = lua["tostring"](obj);
        SPDLOG_INFO("{}", ts.is<string>() ? ts.as<string>() : "?");
      }
    }
    // Remember after running (memory only, no file write), so a helper
    // call in this line still sees the previous command as the last one
    wmtk_bind::note_last_command(s);
  }

  void ExecCommand(const char *command_line) {
    tsc_input.ClosePopup();

    // Canonicalize a fully-spelled (case-insensitive) or unique
    // initials-style command token before sending (engine dispatch
    // itself is case-sensitive); ambiguous/unknown lines pass through
    string line = command_line;
    {
      const char *p = line.c_str();
      while (*p == ' ' || *p == '\t')
        ++p;
      const bool at_prefix = (p[0] == 'I' && p[1] == '@');
      const char *tok_begin = p + (at_prefix ? 2 : 0);
      const char *tok_end = tok_begin;
      while (*tok_end != '\0' && *tok_end != ' ' && *tok_end != '\t')
        ++tok_end;
      const string canon = canonical_tsc_command(
          string(tok_begin, static_cast<size_t>(tok_end - tok_begin)));
      if (!canon.empty() && canon != string(tok_begin, tok_end - tok_begin))
        line = line.substr(0, static_cast<size_t>(tok_begin - line.c_str())) +
               canon + tok_end;
    }

    SPDLOG_INFO("# {}\n", line);

    tsc_input.AddToHistory(line.c_str());

    wmtk_bind::exec_command(line.c_str());

    // On command input, we scroll to bottom even if AutoScroll==false
    ScrollToBottom = true;
  }
};

// Poll the mouse directly: while the engine's modal menu owns the mouse
// our hwnd gets no WM_MOUSE* messages to feed ImGui
static void poll_imgui_mouse() {
  if (we::g_hwnd == nullptr || GetForegroundWindow() != we::g_hwnd)
    return;

  ImGuiIO &io = ImGui::GetIO();

  POINT pt{};
  if (GetCursorPos(&pt) && ScreenToClient(we::g_hwnd, &pt))
    io.AddMousePosEvent(static_cast<float>(pt.x), static_cast<float>(pt.y));

  static const int vk_buttons[] = {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON,
                                   VK_XBUTTON1, VK_XBUTTON2};
  for (int i = 0; i < 5; ++i)
    io.AddMouseButtonEvent(i, (GetAsyncKeyState(vk_buttons[i]) & 0x8000) != 0);
}

void wmtk_imgui_frame(bool scripts_loaded) {
  update_imgui_cursor_policy();

  // Start the Dear ImGui frame
  ImGui_ImplDX9_NewFrame();
  ImGui_ImplWin32_NewFrame();
  poll_imgui_mouse();
  ImGui::NewFrame();

  ImGui::DockSpaceOverViewport(0, nullptr,
                               ImGuiDockNodeFlags_PassthruCentralNode);

  if (g_show_overlay) {
    static Console console;
    console.Draw();
  }

  // Lua UI hook: mods draw ImGui widgets here (wmtk.ui bindings). Runs
  // every rendered frame so mods can do always-on HUDs too
  if (scripts_loaded)
    call_lua("on_imgui");

  // Rendering
  ImGui::EndFrame();
  ImGui::Render();
  ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
}

// Called before/after IDirect3DDevice9::Reset
void wmtk_reset_pre() {
  if (g_imgui_ready && g_dx9_state.imgui_device_objects_valid)
    ImGui_ImplDX9_InvalidateDeviceObjects();
}

void wmtk_reset_post() {
  if (g_imgui_ready && g_dx9_state.last_state == WMTKDX9DeviceState::Ready)
    g_dx9_state.imgui_device_objects_valid =
        ImGui_ImplDX9_CreateDeviceObjects();
}

// Called from our WndProc subclass. Returns true when the message was consumed
// Best-effort shutdown on DLL_PROCESS_DETACH
void wmtk_shutdown() {
  if (g_imgui_ready) {
    update_dx9_imgui_device_state();
    g_dx9_state.last_state = WMTKDX9DeviceState::Unknown;
    g_dx9_state.imgui_device_objects_valid = false;
    ImGui_ImplDX9_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    g_imgui_ready = false;
  }
}

bool wmtk_imgui_is_ready() { return g_imgui_ready; }

bool wmtk_imgui_device_ready() {
  return g_dx9_state.last_state == WMTKDX9DeviceState::Ready &&
         g_dx9_state.imgui_device_objects_valid;
}

void wmtk_imgui_update_device_state() { update_dx9_imgui_device_state(); }

void wmtk_imgui_update_cursor_policy() { update_imgui_cursor_policy(); }
