// wmtk.trace: bulk function-call logging, native and self-contained
// Only active with --trace on the command line (install() gates everything:
// no hooks, no thread, no file otherwise)
// Cave trampolines call trace_on_call (pure C++, no Lua/engine calls), which
// pushes records into a ring buffer drained by a writer thread to JSONL
// Output lines carry raw RVAs only; names are applied offline afterwards

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "core/addr.h"
#include "core/mem.h"
#include "api/common/patch_asm.h"
#include "trace/trace.h"
#include "zstd.h"

using std::string;

// --- Compiled hook thunk (replaces the hand-emitted code cave)
// Entry from trace_veh with esp = orig_esp-8; [esp] = replay block,
// [esp+4] = hook id. Saves flags/GPRs, calls
// trace_on_call(id, ecx, retaddr, stack arg0, stack arg1), restores state,
// restores esp and jumps to the per-hook replay block (stolen bytes + jmp
// back). The replay block stays per hook because the stolen bytes vary.
extern "C" void wmtk_trace_on_call(uint32_t id, uint32_t ecx, uint32_t ret,
                                   uint32_t a0, uint32_t a1);

extern "C" __attribute__((naked)) void wmtk_trace_hook_stub() {
  __asm__ volatile("pushfl\n\t"
                   "pushl %eax\n\t"
                   "pushl %ecx\n\t"
                   "pushl %edx\n\t"
                   "pushl %ebx\n\t"
                   "pushl %esi\n\t"
                   "pushl %edi\n\t"
                   "pushl %ebp\n\t"
                   "pushl 48(%esp)\n\t"
                   "pushl 48(%esp)\n\t"
                   "pushl 48(%esp)\n\t"
                   "pushl 32(%esp)\n\t"
                   "pushl 52(%esp)\n\t"
                   "call _wmtk_trace_on_call\n\t"
                   "addl $20, %esp\n\t"
                   "popl %ebp\n\t"
                   "popl %edi\n\t"
                   "popl %esi\n\t"
                   "popl %ebx\n\t"
                   "popl %edx\n\t"
                   "popl %ecx\n\t"
                   "popl %eax\n\t"
                   "popfl\n\t"
                   "leal 8(%esp), %esp\n\t"
                   "jmp *-8(%esp)\n\t");
}

namespace {

struct Hook {
  uint32_t rva = 0;
  uintptr_t site = 0;
  uint32_t cave = 0;
  uint8_t len = 0;
  uint8_t orig[16] = {};
  volatile LONG hits = 0; // InterlockedIncrement only (sample counter)
};

struct Record {
  uint64_t ticks = 0;
  uint32_t seq = 0; // per-thread entry counter
  uint32_t tid = 0;
  uint32_t fn = 0;     // RVA
  uint32_t caller = 0; // return-address RVA
  uint32_t ecx = 0;
  uint32_t a0 = 0; // first stack arg, raw
  uint32_t a1 = 0; // second stack arg, raw
};

constexpr size_t kRingSize = 1 << 16;
constexpr size_t kRingMask = kRingSize - 1;
constexpr uintptr_t kPreferredBase = 0x400000;

std::vector<Hook> g_hooks;
std::atomic<bool> g_gate{false};
std::atomic<bool> g_installed{false};
std::atomic<bool> g_running{false};
std::atomic<bool> g_patched{false};
std::atomic<uint32_t> g_sample{1};
std::atomic<uint64_t> g_written{0};
std::atomic<uint64_t> g_dropped{0};

std::mutex g_state_mutex; // serializes start/stop/install/hook
std::mutex g_ring_mutex;
std::vector<Record> g_ring;
size_t g_ring_head = 0; // monotonic counters, slot = idx & mask (under mutex)
size_t g_ring_tail = 0;

string g_out_path;
FILE *g_file = nullptr;
HANDLE g_writer = nullptr;
uint64_t g_qpc_hz = 0;

// Entry logger called from every cave trampoline (cdecl, caller cleans up)
// Args pushed by the cave: id, ecx, return address, stack arg0, stack arg1
void __cdecl trace_on_call(uint32_t id, uint32_t ecx, uint32_t ret, uint32_t a0,
                           uint32_t a1) {
  if (!g_running.load(std::memory_order_relaxed) || id == 0 ||
      id > g_hooks.size())
    return;
  Hook &hk = g_hooks[id - 1];
  const uint32_t samp = g_sample.load(std::memory_order_relaxed);
  if (samp > 1) {
    const LONG n = InterlockedIncrement(&hk.hits);
    if (static_cast<uint32_t>(n - 1) % samp != 0)
      return;
  }

  static thread_local uint32_t seq = 0;
  Record rec;
  LARGE_INTEGER qpc{};
  QueryPerformanceCounter(&qpc);
  rec.ticks = static_cast<uint64_t>(qpc.QuadPart);
  rec.seq = ++seq;
  rec.tid = GetCurrentThreadId();
  rec.fn = hk.rva;
  rec.caller = (ret >= we::g_exe_base && ret < we::g_exe_base + we::g_exe_size)
                   ? ret - static_cast<uint32_t>(we::g_exe_base)
                   : ret;
  rec.ecx = ecx;
  rec.a0 = a0;
  rec.a1 = a1;

  std::lock_guard<std::mutex> lock(g_ring_mutex);
  if (g_ring_head - g_ring_tail >= kRingSize) {
    g_dropped.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  if (g_ring.empty())
    g_ring.assign(kRingSize, Record{});
  g_ring[g_ring_head & kRingMask] = rec;
  ++g_ring_head;
}

// --- Minimal x86 length decode for the first instructions at a hook site
// Safe to replay verbatim from a cave: no relative branches, no ret
// Anything undecoded or position-dependent rejects the site

bool decode_one(const uint8_t *p, size_t avail, size_t &len) {
  size_t i = 0;
  bool op66 = false;
  bool op67 = false;
  while (i < avail) {
    const uint8_t b = p[i];
    if (b == 0x66) {
      op66 = true;
      ++i;
      continue;
    }
    if (b == 0x67) {
      op67 = true;
      ++i;
      continue;
    }
    if (b == 0xF0 || b == 0xF2 || b == 0xF3 || b == 0x2E || b == 0x36 ||
        b == 0x3E || b == 0x26 || b == 0x64 || b == 0x65) {
      ++i;
      continue;
    }
    break;
  }
  if (i >= avail)
    return false;
  const uint8_t op = p[i++];

  // ModRM (+ SIB/displacement) byte count at offset `at`, -1 on overflow
  auto modrm_len = [&](size_t at, int &regfield) -> int {
    if (at >= avail)
      return -1;
    const uint8_t m = p[at];
    regfield = (m >> 3) & 7;
    const int mod = m >> 6;
    const int rm = m & 7;
    size_t n = 1;
    if (mod != 3) {
      if (rm == 4) { // SIB follows
        if (at + n >= avail)
          return -1;
        const uint8_t sib = p[at + n++];
        if (mod == 0 && (sib & 7) == 5)
          n += 4;
      } else if (rm == 5 && mod == 0) {
        n += 4;
      }
      if (mod == 1)
        n += 1;
      else if (mod == 2)
        n += 4;
    }
    if (at + n > avail)
      return -1;
    return static_cast<int>(n);
  };

  const size_t imm32sz = op66 ? 2 : 4;
  size_t imm = 0;
  bool modrm = false;
  int regfield = 0;

  if (op == 0x0F) {
    if (i >= avail)
      return false;
    const uint8_t op2 = p[i++];
    if ((op2 >= 0x80 && op2 <= 0x8F) || op2 == 0x05 || op2 == 0x0B ||
        op2 == 0x35 || op2 == 0xFF) // jcc32/syscall/ud2/sysenter/ud0
      return false;
    if (op2 == 0x06 || op2 == 0x08 || op2 == 0x09 || op2 == 0x31 ||
        op2 == 0x77 || op2 == 0xA2 || op2 == 0xA8 || op2 == 0xA9) {
      len = i; // singletons without ModRM
      return true;
    }
    const bool has_modrm =
        op2 == 0x00 || op2 == 0x01 || op2 == 0x02 || op2 == 0x03 ||
        op2 == 0x0D || (op2 >= 0x10 && op2 <= 0x17) ||
        (op2 >= 0x18 && op2 <= 0x1F) || (op2 >= 0x20 && op2 <= 0x23) ||
        (op2 >= 0x28 && op2 <= 0x2F) || (op2 >= 0x40 && op2 <= 0x4F) ||
        (op2 >= 0x50 && op2 <= 0x6F) || (op2 >= 0x70 && op2 <= 0x76) ||
        (op2 >= 0x90 && op2 <= 0x9F) || op2 == 0xAE || op2 == 0xAF ||
        (op2 >= 0xB0 && op2 <= 0xBF) || (op2 >= 0xC0 && op2 <= 0xCF) ||
        op2 == 0xC2 || op2 == 0xC4 || op2 == 0xC5 || op2 == 0xC6 || op2 == 0xC7;
    if (!has_modrm)
      return false;
    const int ml = modrm_len(i, regfield);
    if (ml < 0)
      return false;
    i += static_cast<size_t>(ml);
    if (op2 == 0xBA || op2 == 0xC2 || op2 == 0xC4 || op2 == 0xC5 ||
        (op2 >= 0x70 && op2 <= 0x73))
      i += 1; // group/SSE imm8 (pextrw/pinsrw included)
    if (i > avail)
      return false;
    len = i;
    return true;
  }

  if (op < 0x40) {
    const int sub = op & 7;
    if (sub <= 3)
      modrm = true;
    else if (sub == 4)
      imm = 1;
    else if (sub == 5)
      imm = imm32sz;
  } else if (op >= 0x40 && op <= 0x5F) {
    // inc/dec/push/pop reg
  } else if (op == 0x60 || op == 0x61) {
    // pusha/popa
  } else if (op == 0x62 || op == 0x63) {
    modrm = true;
  } else if (op == 0x68) {
    imm = imm32sz;
  } else if (op == 0x69) {
    modrm = true;
    imm = imm32sz;
  } else if (op == 0x6A) {
    imm = 1;
  } else if (op == 0x6B) {
    modrm = true;
    imm = 1;
  } else if (op >= 0x6C && op <= 0x6F) {
    // ins/outs
  } else if (op >= 0x70 && op <= 0x7F) {
    return false; // jcc8
  } else if (op == 0x80 || op == 0x82) {
    modrm = true;
    imm = 1;
  } else if (op == 0x81) {
    modrm = true;
    imm = imm32sz;
  } else if (op == 0x83) {
    modrm = true;
    imm = 1;
  } else if (op >= 0x84 && op <= 0x8F) {
    modrm = true;
  } else if (op >= 0x90 && op <= 0x9F) {
    // nop/xchg/cbw/pushfd/...
  } else if (op >= 0xA0 && op <= 0xA3) {
    imm = op67 ? 2 : 4; // moffs
  } else if (op >= 0xA4 && op <= 0xA7) {
    // string ops
  } else if (op == 0xA8) {
    imm = 1;
  } else if (op == 0xA9) {
    imm = imm32sz;
  } else if (op >= 0xAA && op <= 0xAF) {
    // string ops
  } else if (op >= 0xB0 && op <= 0xB7) {
    imm = 1;
  } else if (op >= 0xB8 && op <= 0xBF) {
    imm = imm32sz;
  } else if (op == 0xC0 || op == 0xC1) {
    modrm = true;
    imm = 1;
  } else if (op == 0xC2 || op == 0xC3 || op == 0xCA || op == 0xCB) {
    return false; // ret
  } else if (op == 0xC4 || op == 0xC5) {
    modrm = true;
  } else if (op == 0xC6) {
    modrm = true;
    imm = 1;
  } else if (op == 0xC7) {
    modrm = true;
    imm = imm32sz;
  } else if (op == 0xC8) {
    imm = 3; // enter imm16, imm8
  } else if (op == 0xC9) {
    // leave
  } else if (op == 0xCC || op == 0xCE || op == 0xF1) {
    // int3/into/int1
  } else if (op == 0xCD) {
    imm = 1;
  } else if (op == 0xCF) {
    return false; // iret
  } else if (op >= 0xD0 && op <= 0xD3) {
    modrm = true;
  } else if (op == 0xD4 || op == 0xD5) {
    imm = 1;
  } else if (op == 0xD6 || op == 0xD7) {
    // salc/xlat
  } else if (op >= 0xD8 && op <= 0xDF) {
    modrm = true; // x87
  } else if (op >= 0xE0 && op <= 0xE3) {
    return false; // loop/jcxz
  } else if (op >= 0xE4 && op <= 0xE7) {
    imm = 1;
  } else if (op >= 0xE8 && op <= 0xEB) {
    return false; // call/jmp rel, jmp8
  } else if (op == 0xEA) {
    return false; // jmp far
  } else if (op >= 0xEC && op <= 0xEF) {
    // in/out dx
  } else if (op == 0xF4 || op == 0xF5) {
    // hlt/cmc
  } else if (op == 0xF6) {
    modrm = true; // imm8 when reg field is 0/1, resolved below
  } else if (op == 0xF7) {
    modrm = true; // imm32 when reg field is 0/1, resolved below
  } else if (op == 0xFE || op == 0xFF) {
    modrm = true;
  } else {
    return false;
  }

  if (modrm) {
    const int ml = modrm_len(i, regfield);
    if (ml < 0)
      return false;
    i += static_cast<size_t>(ml);
    if (op == 0xF6 && (regfield == 0 || regfield == 1))
      imm = 1;
    else if (op == 0xF7 && (regfield == 0 || regfield == 1))
      imm = imm32sz;
  }
  i += imm;
  if (i > avail)
    return false;
  len = i;
  return true;
}

// Bytes to overwrite at the site: whole instructions totalling >= 5
bool patch_len_for(const uint8_t *p, size_t avail, size_t &out) {
  size_t total = 0;
  while (total < 5) {
    size_t one = 0;
    if (!decode_one(p + total, avail - total, one))
      return false;
    total += one;
    if (total > 12)
      return false;
  }
  out = total;
  return true;
}

// --- Paths

string exe_dir() {
  wchar_t buf[MAX_PATH];
  const DWORD n = GetModuleFileNameW(we::g_exe_module, buf, MAX_PATH);
  if (n == 0)
    return ".";
  const int len = WideCharToMultiByte(CP_UTF8, 0, buf, static_cast<int>(n),
                                      nullptr, 0, nullptr, nullptr);
  if (len <= 0)
    return ".";
  string s(static_cast<size_t>(len), '\0');
  WideCharToMultiByte(CP_UTF8, 0, buf, static_cast<int>(n), s.data(), len,
                      nullptr, nullptr);
  const size_t pos = s.find_last_of("\\/");
  return pos == string::npos ? string(".") : s.substr(0, pos);
}

string default_out_path() {
  return exe_dir() + "\\.wmtk\\traces\\trace.jsonl.zst";
}

// Create every directory component of path's parent dir (best effort)
void ensure_parent_dir(const string &path) {
  const size_t pos = path.find_last_of("\\/");
  if (pos == string::npos)
    return;
  const string dir = path.substr(0, pos);
  for (size_t i = 1; i <= dir.size(); ++i) {
    if (i == dir.size() || dir[i] == '\\' || dir[i] == '/')
      CreateDirectoryA(dir.substr(0, i).c_str(), nullptr);
  }
}

uint32_t normalize_rva(uint32_t v) {
  // Accept preferred-image VA (0x400000-based) or plain RVA
  if (v >= kPreferredBase && we::g_exe_size != 0 &&
      v < kPreferredBase + we::g_exe_size)
    return v - static_cast<uint32_t>(kPreferredBase);
  return v;
}

// --- Hook install

// --- INT3 dispatch
// Sites are patched with a single 0xCC byte (atomic, no thread-suspend
// race: a thread executing anywhere in the span either runs the original
// bytes or takes the int3). The vectored handler redirects EIP to the
// hook's cave, which replays the original instructions and jumps back
struct SiteIndex {
  std::vector<uint32_t> sites; // sorted runtime addresses
  std::vector<uint32_t> ids;   // parallel hook id (index+1 in g_hooks)
};
std::atomic<SiteIndex *> g_site_index{nullptr};
bool g_veh_registered = false; // under g_state_mutex

void rebuild_site_index() {
  auto *idx = new SiteIndex(); // leaked on rebuild, published atomically
  std::vector<std::pair<uint32_t, uint32_t>> pairs;
  pairs.reserve(g_hooks.size());
  for (size_t i = 0; i < g_hooks.size(); ++i)
    pairs.emplace_back(static_cast<uint32_t>(g_hooks[i].site),
                       static_cast<uint32_t>(i) + 1);
  std::sort(pairs.begin(), pairs.end());
  idx->sites.reserve(pairs.size());
  idx->ids.reserve(pairs.size());
  for (const auto &p : pairs) {
    idx->sites.push_back(p.first);
    idx->ids.push_back(p.second);
  }
  g_site_index.store(idx, std::memory_order_release);
}

LONG CALLBACK trace_veh(EXCEPTION_POINTERS *ep) {
  if (ep->ExceptionRecord->ExceptionCode != STATUS_BREAKPOINT)
    return EXCEPTION_CONTINUE_SEARCH;
  // EIP cell: MS CONTEXT offset 0xB8 (raw offset: the mingw header layout
  // differs from the layout Wine fills - see CONTEXT shift note in code.md)
  // Try both the raw cell and the header's Eip field, accept site or site+1
  auto *raw_eip = reinterpret_cast<DWORD *>(
      reinterpret_cast<char *>(ep->ContextRecord) + 0xB8);
  DWORD *cells[2] = {raw_eip, &ep->ContextRecord->Eip};
  const SiteIndex *idx = g_site_index.load(std::memory_order_relaxed);
  if (idx == nullptr)
    return EXCEPTION_CONTINUE_SEARCH;
  const uint32_t *begin = idx->sites.data();
  const uint32_t *end = begin + idx->sites.size();
  for (DWORD *cell : cells) {
    const uint32_t v = static_cast<uint32_t>(*cell);
    if (v == 0)
      continue;
    // Wine reports EIP at the int3 address; Windows reports site+1.
    // Accept either candidate from either cell
    const uint32_t cands[2] = {v - 1, v};
    for (uint32_t at : cands) {
      const uint32_t *it = std::lower_bound(begin, end, at);
      if (it == end || *it != at)
        continue;
      const uint32_t id = idx->ids[static_cast<size_t>(it - begin)];
      Hook &hk = g_hooks[id - 1];
      // Pass replay block + id below the original stack, switch to the
      // compiled thunk; it restores esp and jumps to the replay block
      auto *raw_esp = reinterpret_cast<DWORD *>(
          reinterpret_cast<char *>(ep->ContextRecord) + 0xC4);
      const uint32_t orig_esp = *raw_esp;
      auto *sp = reinterpret_cast<uint32_t *>(static_cast<uintptr_t>(orig_esp));
      sp[-2] = hk.cave;
      sp[-1] = id;
      *raw_esp = orig_esp - 8;
      ep->ContextRecord->Esp = orig_esp - 8;
      *cell = static_cast<uint32_t>(
          reinterpret_cast<uintptr_t>(&wmtk_trace_hook_stub));
      return EXCEPTION_CONTINUE_EXECUTION;
    }
  }
  return EXCEPTION_CONTINUE_SEARCH;
}

bool ensure_veh() {
  if (g_veh_registered)
    return true;
  if (AddVectoredExceptionHandler(1, trace_veh) == nullptr) {
    SPDLOG_WARN("wmtk.trace: AddVectoredExceptionHandler failed");
    return false;
  }
  g_veh_registered = true;
  return true;
}

// Per-hook replay block: only the overwritten original instructions plus a
// jump back to site+len. The save/call/restore thunk is the compiled stub.
bool build_replay(Hook &hk) {
  string code(reinterpret_cast<const char *>(hk.orig), hk.len);
  code += patch_asm::encode_jmp(hk.cave + code.size(), hk.site + hk.len);
  return patch_asm::protect_write(hk.cave, code.data(), code.size());
}

bool try_add_hook(uint32_t rva, uintptr_t limit, string &why) {
  const uintptr_t site = we::g_exe_base + rva;
  if (rva == 0 || site < we::g_exe_base || site + 16 > limit ||
      site + 16 > we::g_exe_base + we::g_exe_size) {
    why = "range";
    return false;
  }
  if (!region_ok(ptr_at<const void>(site), 16)) {
    why = "unreadable";
    return false;
  }
  Hook hk;
  hk.rva = rva;
  hk.site = site;
  memcpy(hk.orig, ptr_at<const void>(site), 16);
  if (hk.orig[0] == 0xE9) {
    why = "already-jmp";
    return false;
  }
  if (hk.orig[0] == 0xCC) {
    why = "int3-pad"; // cave replay would re-trigger the breakpoint
    return false;
  }
  size_t len = 0;
  if (!patch_len_for(hk.orig, 16, len)) {
    why = "decode";
    return false;
  }
  if (site + len > limit) {
    why = "crosses-next";
    return false;
  }
  hk.len = static_cast<uint8_t>(len);
  hk.cave = static_cast<uint32_t>(patch_asm::find_code_cave(hk.len + 5));
  if (hk.cave == 0) {
    why = "nocave";
    return false;
  }
  if (!build_replay(hk)) {
    why = "cave-write";
    return false;
  }
  g_hooks.push_back(hk);
  return true;
}

bool patch_byte(uintptr_t site, uint8_t byte) {
  return patch_asm::protect_write(site, &byte, 1);
}

bool patch_all_sites() {
  if (!ensure_veh())
    return false;
  rebuild_site_index(); // publish before any 0xCC lands
  size_t ok = 0;
  size_t fail = 0;
  for (const Hook &hk : g_hooks) {
    if (patch_byte(hk.site, 0xCC))
      ++ok;
    else
      ++fail;
  }
  g_patched.store(fail == 0, std::memory_order_relaxed);
  SPDLOG_DEBUG("wmtk.trace: sites patched ok={} fail={}", ok, fail);
  return fail == 0;
}

bool unpatch_all_sites() {
  size_t fail = 0;
  for (const Hook &hk : g_hooks) {
    if (!patch_byte(hk.site, hk.orig[0]))
      ++fail;
  }
  g_patched.store(false, std::memory_order_relaxed);
  return fail == 0;
}

bool patch_one_site(const Hook &hk) {
  if (!ensure_veh())
    return false;
  rebuild_site_index();
  return patch_byte(hk.site, 0xCC);
}

// --- Writer thread

DWORD WINAPI writer_main(void *) {
  std::vector<Record> batch;
  batch.reserve(4096);
  char line[256];

  // Zstd stream (level 9: middle ground - levels 2-5 are paradoxically
  // worse than 1 on this hex-heavy text; 9 adds ~18% ratio at ~75MB/s,
  // writer thread only, feed rate peaks near 20MB/s during startup)
  // One complete frame per batch (e_end + reset): a hard kill loses at
  // most the single in-flight batch, every earlier batch is a clean
  // frame. Graceful exit (trace::stop via DLL detach) adds a final
  // empty frame and the file ends cleanly with no premature-end warning
  ZSTD_CCtx *cctx = ZSTD_createCStream();
  if (cctx != nullptr)
    ZSTD_initCStream(cctx, 9);
  std::vector<char> compbuf(ZSTD_CStreamOutSize());
  auto compress_write = [&](const string &data, bool end) {
    if (g_file == nullptr)
      return;
    if (cctx == nullptr) { // alloc failed: raw passthrough fallback
      fwrite(data.data(), 1, data.size(), g_file);
      return;
    }
    ZSTD_inBuffer in{data.data(), data.size(), 0};
    const ZSTD_EndDirective dir = end ? ZSTD_e_end : ZSTD_e_flush;
    while (true) {
      ZSTD_outBuffer out{compbuf.data(), compbuf.size(), 0};
      const size_t ret = ZSTD_compressStream2(cctx, &out, &in, dir);
      if (ZSTD_isError(ret)) {
        SPDLOG_WARN("wmtk.trace: zstd compress error: {}",
                    ZSTD_getErrorName(ret));
        break;
      }
      if (out.pos > 0)
        fwrite(compbuf.data(), 1, out.pos, g_file);
      if (ret == 0)
        break;
    }
    if (end && cctx != nullptr)
      ZSTD_initCStream(cctx, 9); // start the next frame fresh
  };

  // Header line goes through the compressor like every record
  {
    const int n =
        snprintf(line, sizeof(line),
                 "{\"wmtk_trace\":1,\"qpc_hz\":%llu,\"exe_base\":\"%x\","
                 "\"hooked\":%zu}\n",
                 static_cast<unsigned long long>(g_qpc_hz),
                 static_cast<uint32_t>(we::g_exe_base), g_hooks.size());
    if (n > 0)
      compress_write(string(line, static_cast<size_t>(n)), true);
    fflush(g_file);
  }

  while (true) {
    batch.clear();
    {
      std::lock_guard<std::mutex> lock(g_ring_mutex);
      const size_t n = std::min(g_ring_head - g_ring_tail, size_t{4096});
      for (size_t k = 0; k < n; ++k)
        batch.push_back(g_ring[(g_ring_tail + k) & kRingMask]);
      g_ring_tail += n;
    }
    if (batch.empty()) {
      if (!g_running.load(std::memory_order_relaxed))
        break;
      Sleep(2);
      continue;
    }
    string out;
    out.reserve(batch.size() * 96);
    for (const Record &rec : batch) {
      const int n =
          snprintf(line, sizeof(line),
                   "{\"t\":%llu,\"tid\":%lu,\"n\":%u,\"f\":\"%x\",\"c\":\"%x\","
                   "\"ecx\":\"%x\",\"a0\":\"%x\",\"a1\":\"%x\"}\n",
                   static_cast<unsigned long long>(rec.ticks),
                   static_cast<unsigned long>(rec.tid), rec.seq, rec.fn,
                   rec.caller, rec.ecx, rec.a0, rec.a1);
      if (n > 0)
        out.append(line, static_cast<size_t>(n));
    }
    compress_write(out, true);
    if (g_file != nullptr)
      fflush(g_file);
    g_written.fetch_add(batch.size(), std::memory_order_relaxed);
  }
  compress_write(string(), true); // close the zstd frame
  if (g_file != nullptr)
    fflush(g_file);
  if (cctx != nullptr)
    ZSTD_freeCStream(cctx);
  return 0;
}

bool hook_one(uint32_t v) {
  if (!g_gate.load(std::memory_order_relaxed))
    return false;
  if (!we::resolve_exe_module() || we::g_exe_module == nullptr) {
    SPDLOG_WARN("wmtk.trace: hook: exe module not resolved");
    return false;
  }
  const uint32_t rva = normalize_rva(v);
  for (const Hook &hk : g_hooks)
    if (hk.rva == rva)
      return true; // already hooked
  bool need_start = false;
  {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    if (!g_installed.load(std::memory_order_relaxed)) {
      g_hooks.reserve(20000);
      if (g_out_path.empty())
        g_out_path = default_out_path();
      g_installed.store(true, std::memory_order_relaxed);
    }
    string why;
    const uintptr_t limit = we::g_exe_base + we::g_exe_size;
    if (!try_add_hook(rva, limit, why)) {
      SPDLOG_WARN("wmtk.trace: hook rva=0x{:x} rejected ({})", rva, why);
      return false;
    }
    if (g_patched.load(std::memory_order_relaxed)) {
      if (!patch_one_site(g_hooks.back())) {
        SPDLOG_WARN("wmtk.trace: hook rva=0x{:x} site patch failed", rva);
        return false;
      }
    }
    need_start = !g_running.load(std::memory_order_relaxed);
  }
  if (need_start) // outside the lock: start() takes g_state_mutex itself
    return trace::start();
  return true;
}

std::vector<uint32_t> load_rva_list(const string &path, bool &found) {
  std::vector<uint32_t> out;
  found = false;
  FILE *f = nullptr;
  if (fopen_s(&f, path.c_str(), "r") != 0 || f == nullptr)
    return out;
  found = true;
  char buf[128];
  while (fgets(buf, sizeof(buf), f) != nullptr) {
    char *end = nullptr;
    const unsigned long v = strtoul(buf, &end, 16);
    if (end == buf)
      continue; // blank/comment lines
    out.push_back(normalize_rva(static_cast<uint32_t>(v)));
  }
  fclose(f);
  return out;
}

} // namespace

extern "C" void wmtk_trace_on_call(uint32_t id, uint32_t ecx, uint32_t ret,
                                   uint32_t a0, uint32_t a1) {
  trace_on_call(id, ecx, ret, a0, a1);
}

namespace trace {

bool start() {
  std::lock_guard<std::mutex> lock(g_state_mutex);
  if (!g_gate.load(std::memory_order_relaxed)) {
    SPDLOG_WARN("wmtk.trace: start refused, --trace not present");
    return false;
  }
  if (g_running.load(std::memory_order_relaxed))
    return true;
  if (g_hooks.empty()) {
    SPDLOG_WARN("wmtk.trace: start: no hooks installed");
    return false;
  }
  if (g_ring.empty())
    g_ring.assign(kRingSize, Record{});
  if (g_qpc_hz == 0) {
    LARGE_INTEGER hz{};
    QueryPerformanceFrequency(&hz);
    g_qpc_hz = static_cast<uint64_t>(hz.QuadPart);
  }
  if (g_out_path.empty())
    g_out_path = default_out_path();
  ensure_parent_dir(g_out_path);
  if (fopen_s(&g_file, g_out_path.c_str(), "wb") != 0 || g_file == nullptr) {
    SPDLOG_WARN("wmtk.trace: cannot open {} for writing", g_out_path);
    return false;
  }
  // Header line is written by writer_main through the compressor
  if (!g_patched.load(std::memory_order_relaxed)) {
    if (!patch_all_sites()) {
      fclose(g_file);
      g_file = nullptr;
      return false;
    }
  }
  g_running.store(true, std::memory_order_relaxed);
  g_writer = CreateThread(nullptr, 0, writer_main, nullptr, 0, nullptr);
  if (g_writer == nullptr) {
    g_running.store(false, std::memory_order_relaxed);
    unpatch_all_sites();
    fclose(g_file);
    g_file = nullptr;
    SPDLOG_WARN("wmtk.trace: writer thread create failed");
    return false;
  }
  SPDLOG_INFO("wmtk.trace: logging to {} ({} hooks)", g_out_path,
              g_hooks.size());
  return true;
}

bool stop() {
  std::lock_guard<std::mutex> lock(g_state_mutex);
  const bool was = g_running.load(std::memory_order_relaxed);
  g_running.store(false, std::memory_order_relaxed);
  if (g_writer != nullptr) {
    // Bounded join: stop() also runs from DLL_PROCESS_DETACH (loader lock
    // held); the writer drains in milliseconds normally, but never hang
    // process exit on it - on timeout abandon file+writer to the OS
    if (WaitForSingleObject(g_writer, 3000) != WAIT_OBJECT_0) {
      SPDLOG_WARN("wmtk.trace: writer did not stop in 3s, abandoning");
      return was;
    }
    CloseHandle(g_writer);
    g_writer = nullptr;
  }
  if (g_file != nullptr) {
    fclose(g_file);
    g_file = nullptr;
  }
  if (g_patched.load(std::memory_order_relaxed))
    unpatch_all_sites();
  if (was)
    SPDLOG_INFO("wmtk.trace: stopped written={} dropped={}",
                g_written.load(std::memory_order_relaxed),
                g_dropped.load(std::memory_order_relaxed));
  return was;
}

bool install(const std::vector<string> &args) {
  for (const string &a : args) {
    if (a == "--trace") {
      g_gate.store(true, std::memory_order_relaxed);
      break;
    }
  }
  if (!g_gate.load(std::memory_order_relaxed)) {
    SPDLOG_DEBUG("wmtk.trace: --trace not present, tracing disabled");
    return false;
  }
  if (g_installed.load(std::memory_order_relaxed))
    return true;
  if (!we::resolve_exe_module() || we::g_exe_module == nullptr) {
    SPDLOG_WARN("wmtk.trace: exe module not resolved, tracing not installed");
    return false;
  }
  g_out_path = default_out_path();
  const string list_path = exe_dir() + "\\.wmtk\\traces\\trace_rvas.txt";
  bool found = false;
  std::vector<uint32_t> rvas = load_rva_list(list_path, found);
  {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    g_hooks.reserve(20000);
    if (!found) {
      SPDLOG_WARN("wmtk.trace: {} not found, bulk list empty (wmtk.trace.hook "
                  "still available)",
                  list_path);
      g_installed.store(true, std::memory_order_relaxed);
      return true;
    }
    std::sort(rvas.begin(), rvas.end());
    rvas.erase(std::unique(rvas.begin(), rvas.end()), rvas.end());

    std::map<string, size_t> skipped;
    for (size_t i = 0; i < rvas.size(); ++i) {
      const uintptr_t limit = (i + 1 < rvas.size())
                                  ? we::g_exe_base + rvas[i + 1]
                                  : we::g_exe_base + we::g_exe_size;
      string why;
      if (!try_add_hook(rvas[i], limit, why)) {
        ++skipped[why];
        if (why == "nocave")
          break; // cave space exhausted, rest will fail same way
      }
    }
    g_installed.store(true, std::memory_order_relaxed);
    string reasons;
    for (const auto &kv : skipped) {
      if (!reasons.empty())
        reasons += ' ';
      reasons += kv.first + "=" + std::to_string(kv.second);
    }
    SPDLOG_INFO("wmtk.trace: hooked={} skipped={} ({})", g_hooks.size(),
                rvas.size() - g_hooks.size(), reasons);
  }
  if (!g_hooks.empty()) // outside the lock: start() takes it itself
    return start();
  return true;
}

void register_all(sol::state &lua) {
  auto t = lua.create_table();
  t.set_function("start", [] { return start(); });
  t.set_function("stop", [] { return stop(); });
  t.set_function("hook",
                 [](double v) { return hook_one(static_cast<uint32_t>(v)); });
  t.set_function("set_sample", [](uint32_t n) {
    g_sample.store(n == 0 ? 1 : n, std::memory_order_relaxed);
    return n == 0 ? 1 : n;
  });
  t.set_function("file", [](const string &p) {
    if (g_running.load(std::memory_order_relaxed)) {
      SPDLOG_WARN("wmtk.trace: file() ignored while running");
      return false;
    }
    if (p.empty())
      return false;
    std::lock_guard<std::mutex> lock(g_state_mutex);
    g_out_path = p;
    return true;
  });
  t.set_function("path", [] { return g_out_path; });
  t.set_function("status", [](sol::this_state ts) {
    sol::state_view lua(ts);
    auto st = lua.create_table();
    st["gated"] = g_gate.load(std::memory_order_relaxed);
    st["installed"] = g_installed.load(std::memory_order_relaxed);
    st["running"] = g_running.load(std::memory_order_relaxed);
    st["patched"] = g_patched.load(std::memory_order_relaxed);
    st["hooked"] = g_hooks.size();
    st["written"] =
        static_cast<double>(g_written.load(std::memory_order_relaxed));
    st["dropped"] =
        static_cast<double>(g_dropped.load(std::memory_order_relaxed));
    st["sample"] = g_sample.load(std::memory_order_relaxed);
    st["file"] = g_out_path;
    return st;
  });
  lua["wmtk"]["trace"] = t;
}

} // namespace trace
