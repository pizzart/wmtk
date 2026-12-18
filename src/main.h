#pragma once

// Process-level initialization orchestrator: calls each subsystem init in
// dependency order. Idempotent; safe to call from the init thread and from
// the frame loop for lazy (engine/device-dependent) parts.
void wmtk_main_init();
