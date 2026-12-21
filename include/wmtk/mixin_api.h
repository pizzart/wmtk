#pragma once

// Public mixin ABI: hook context snapshot + C handler registration
// Lua-side API (mixin.inject) is documented in src/mixin.cpp; this header
// is the stable surface external mod DLLs compile against

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WMTK_MOD_ABI_VERSION 2

// Action a handler requests via HookCtx.action (bridge commits after return)
typedef enum WmtkHookAction {
  WMTK_ACT_PASS = 0, // resume normally (cont / replay stolen bytes)
  WMTK_ACT_EXIT = 1, // fake return at function head (ret regs from ret_lo/hi)
  WMTK_ACT_JUMP = 2, // resume at jump_target (runtime VA)
  WMTK_ACT_SKIP_CALL = 3, // at=call shift=before: skip call, resume cont
                          // (ret regs from ret_lo/hi, cave cleans call args)
  WMTK_ACT_UNWIND = 4,    // restore head snapshot, return to caller
                          // (unwind=true; pending data in per-inject buffer)
} WmtkHookAction;

// Snapshot handed to C handlers. Registers are the values at the hook site;
// the bridge writes them back before resuming game code
typedef struct WmtkHookCtx {
  uint32_t eax;
  uint32_t ecx;
  uint32_t edx;
  uint32_t ebx;
  uint32_t esi;
  uint32_t edi;
  uint32_t ebp;
  uint32_t eflags;
  uint32_t orig_esp;    // esp at hook site (return addr at [orig_esp])
  uint32_t return_addr; // [orig_esp]
  int action;           // WmtkHookAction, in/out
  uint32_t jump_target; // runtime VA, valid when action == WMTK_ACT_JUMP
  uint32_t ret_lo;      // return value low dword (EAX / ST0 bits / low half)
  uint32_t ret_hi;      // return value high dword (EDX for i64)
  int has_ret;          // ret_lo/ret_hi valid on PASS-at-return hooks
  void *user;           // opaque core pointer, do not dereference
} WmtkHookCtx;

typedef int (*WmtkHookHandler)(WmtkHookCtx *ctx);

// Stack arguments at a head hook sit at orig_esp+4+4*i (thiscall/cdecl/stdcall)
static inline uint32_t *wmtk_ctx_arg_ptr(WmtkHookCtx *ctx, int idx) {
  return (uint32_t *)(uintptr_t)(ctx->orig_esp + 4 + (uint32_t)idx * 4);
}

static inline uint32_t wmtk_ctx_arg(WmtkHookCtx *ctx, int idx) {
  return *wmtk_ctx_arg_ptr(ctx, idx);
}

static inline void wmtk_ctx_set_arg(WmtkHookCtx *ctx, int idx, uint32_t v) {
  *wmtk_ctx_arg_ptr(ctx, idx) = v;
}

// Register a named C handler for mixin.inject_c. Returns 1 on success
int wmtk_mixin_register_c(const char *name, WmtkHookHandler fn);

// Unique-name resolution over the built-in registry (data/*.txt).
// Preferred-image VAs in, runtime VAs out; 0 when absent or ambiguous
uintptr_t wmtk_resolve_va(const char *name);
// Runtime address of a named global (pointer variable), 0 when unresolved
uintptr_t wmtk_resolve_global(const char *name);

#ifdef __cplusplus
} // extern "C"
#endif
