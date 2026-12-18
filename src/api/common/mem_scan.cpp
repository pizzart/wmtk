// mem_scan.cpp - common process-memory pattern scan (three adjacent values)

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include "api/common/mem_scan.h"

#include <windows.h>

#include <cstdint>
#include <vector>

#include "core/addr.h"
#include "core/mem.h"

namespace mem_scan {

// Scan all committed writable regions for a run of three values near
// (x,y,z). is_f64 selects 64-bit floats; results capped at 65536 addresses
ScanResult scan_pattern(double x, double y, double z, double tol, bool is_f64) {
  ScanResult result;
  const size_t esz = is_f64 ? 8 : 4;
  const double lo_x = x - tol, hi_x = x + tol;
  const double lo_y = y - tol, hi_y = y + tol;
  const double lo_z = z - tol, hi_z = z + tol;
  const size_t kMaxKeep = 65536;

  uintptr_t addr = 0x10000;
  MEMORY_BASIC_INFORMATION mbi{};
  while (addr < 0x7FFE0000 &&
         VirtualQuery(ptr_at<const void>(addr), &mbi, sizeof(mbi)) != 0) {
    uintptr_t next = addr_of(mbi.BaseAddress) + mbi.RegionSize;
    const bool readable =
        mbi.State == MEM_COMMIT &&
        (mbi.Protect & (PAGE_READWRITE | PAGE_WRITECOPY |
                        PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) &&
        !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD));
    if (readable && mbi.RegionSize >= esz * 3) {
      const unsigned char *p =
          reinterpret_cast<const unsigned char *>(mbi.BaseAddress);
      const size_t n = mbi.RegionSize / esz;
      for (size_t i = 0; i + 2 < n; ++i) {
        double a, b, c;
        if (is_f64) {
          const double *d = reinterpret_cast<const double *>(p);
          a = d[i];
          b = d[i + 1];
          c = d[i + 2];
        } else {
          const float *f = reinterpret_cast<const float *>(p);
          a = f[i];
          b = f[i + 1];
          c = f[i + 2];
        }
        if (a >= lo_x && a <= hi_x && b >= lo_y && b <= hi_y && c >= lo_z &&
            c <= hi_z) {
          ++result.count;
          if (result.addrs.size() < kMaxKeep)
            result.addrs.push_back(addr_of(mbi.BaseAddress) + i * esz);
        }
      }
    }
    addr = next > addr ? next : addr + 0x1000;
  }
  result.capped = result.count > result.addrs.size();
  return result;
}

} // namespace mem_scan
