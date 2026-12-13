#pragma once

#include <cstdint>

namespace prefixsim {

// Session 0 denotes an absent label, not a shared session. Count each reuse
// edge once, independently of the legacy zero-ID grouping used by policies.
struct SessionReuseBounds {
  uint64_t known_same = 0;
  uint64_t known_cross = 0;
  uint64_t unknown = 0;

  void add(uint64_t previous, uint64_t current) {
    if (previous == 0 || current == 0) {
      ++unknown;
    } else if (previous == current) {
      ++known_same;
    } else {
      ++known_cross;
    }
  }

  uint64_t total() const { return known_same + known_cross + unknown; }
  uint64_t lower_numerator() const { return known_cross; }
  uint64_t upper_numerator() const { return known_cross + unknown; }
};

}  // namespace prefixsim
