// exec_api.cpp - common queued TSC/console command executor
// Commands are queued and flushed after Present returns (outside D3D)

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include "api/common/exec_api.h"

#include <windows.h>

#include <cstring>
#include <deque>
#include <mutex>
#include <string>

#include <spdlog/spdlog.h>

#include "core/addr.h"
#include "core/mem.h"
#include "core/tsc_commands.h"

using std::string;

namespace exec_api {

namespace {

struct ExecJob {
  string cmd;
  bool console;
};

std::mutex g_exec_mutex;
std::deque<ExecJob> &exec_queue() {
  static std::deque<ExecJob> q;
  return q;
}

// First token of a command line (leading blanks and an optional I@
// script prefix stripped) for interpreter routing
string exec_first_token(const char *cmd) {
  if (cmd == nullptr)
    return string();
  while (*cmd == ' ' || *cmd == '\t')
    ++cmd;
  if (cmd[0] == 'I' && cmd[1] == '@')
    cmd += 2;
  string tok;
  while (*cmd != '\0' && *cmd != ' ' && *cmd != '\t')
    tok.push_back(*cmd++);
  return tok;
}

bool is_console_command(const char *cmd) {
  const string tok = exec_first_token(cmd);
  if (tok.empty())
    return false;
  for (const char *c : wmtk_tsc::kTscConsoleCommands)
    if (tok.size() == strlen(c) && starts_with_ci(tok, c))
      return true;
  return false;
}

bool queue_exec(const char *cmd, bool console) {
  if (cmd == nullptr || *cmd == '\0') {
    SPDLOG_WARN("wmtk.exec: empty command");
    return false;
  }
  std::lock_guard<std::mutex> lock(g_exec_mutex);
  exec_queue().push_back({cmd, console});
  return true;
}

void run_exec(const ExecJob &job) {
  if (!we::resolve_exe_module()) {
    SPDLOG_WARN("wmtk.exec: exe module unresolved");
    return;
  }
  void *tsc = we::tsc_state();
  if (tsc == nullptr) {
    SPDLOG_WARN("wmtk.exec: tsc_state object null (engine not ready?)");
    return;
  }
  if (job.console) {
    if (we::exec_tsc == nullptr) {
      SPDLOG_WARN("wmtk.exec_console: exec_tsc fn ptr null");
      return;
    }
    SPDLOG_INFO("wmtk.exec_console: tsc=0x{:08X} cmd='{}'",
                static_cast<unsigned>(addr_of(tsc)), job.cmd);
    we::exec_tsc(tsc, "%s", job.cmd.c_str());
    SPDLOG_INFO("wmtk.exec_console: returned");
    return;
  }
  if (we::exec_script == nullptr) {
    SPDLOG_WARN("wmtk.exec: exec_script fn ptr null");
    return;
  }
  SPDLOG_INFO("wmtk.exec: tsc=0x{:08X} cmd='{}'",
              static_cast<unsigned>(addr_of(tsc)), job.cmd);
  we::exec_script(tsc, job.cmd.c_str(), 0);
  SPDLOG_INFO("wmtk.exec: returned");
}

} // namespace

bool exec_command(const char *cmd) { return queue_exec(cmd, false); }
bool exec_console_command(const char *cmd) { return queue_exec(cmd, true); }
bool exec_dispatch_command(const char *cmd) {
  return queue_exec(cmd, is_console_command(cmd));
}

int flush_exec_queue() {
  std::deque<ExecJob> jobs;
  {
    std::lock_guard<std::mutex> lock(g_exec_mutex);
    jobs.swap(exec_queue());
  }
  for (const ExecJob &job : jobs)
    run_exec(job);
  return static_cast<int>(jobs.size());
}

} // namespace exec_api
