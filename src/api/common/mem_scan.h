#pragma once

#include <cstdint>
#include <vector>

// Common memory pattern scan: runs of three adjacent f32/f64 values near
// (x, y, z) in committed writable regions
namespace mem_scan {

struct ScanResult {
  std::vector<uintptr_t> addrs; // matched addresses (capped at 65536)
  uint64_t count = 0;           // total match count before cap
  bool capped = false;          // true when count > addrs.size()
};

ScanResult scan_pattern(double x, double y, double z, double tol, bool is_f64);

} // namespace mem_scan
