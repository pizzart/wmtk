// main.cpp - initialization orchestration only: each building block owns
// its own init, this file just calls them in order

#include "main.h"

#include "core/core.h"
#include "crash/crash.h"
#include "logging/logging.h"
#include "mod/mod_runtime.h"
#include "ui/ui.h"

void wmtk_main_init() {
  logging::init();
  crash::init();
  wmtk_core::init();
  ui::init();
  mod_runtime::init();
}
