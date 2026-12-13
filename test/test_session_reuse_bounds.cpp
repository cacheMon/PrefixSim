#include "../tools/session_reuse_bounds.hpp"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstdint>

static void check(bool ok) {
  if (!ok) {
    std::fputs("SessionReuseBounds regression failure\n", stderr);
    std::abort();
  }
}

int main() {
  using prefixsim::SessionReuseBounds;
  // Four requests may have missing labels; five block-reuse edges share
  // vertices, so possible completions cannot treat edges as independent.
  constexpr std::array<std::array<int, 2>, 5> edges = {
      {{0, 1}, {0, 2}, {1, 2}, {1, 3}, {2, 3}}};
  uint64_t completions = 0;
  for (int mask = 0; mask < 81; ++mask) {
    std::array<uint64_t, 4> observed{};
    int m = mask;
    for (auto &label : observed) {
      label = m % 3;
      m /= 3;
    }
    SessionReuseBounds bounds;
    uint64_t known = 0, unknown = 0;
    for (auto edge : edges) {
      const auto a = observed[edge[0]], b = observed[edge[1]];
      bounds.add(a, b);
      if (a == 0 || b == 0) ++unknown;
      else ++known;
    }
    check(bounds.total() == edges.size());
    check(bounds.unknown == unknown);
    check(bounds.known_same + bounds.known_cross == known);
    // Include four possible new session IDs in addition to the two known
    // labels, covering every equality partition of the four vertices.
    for (int assignment = 0; assignment < 1296; ++assignment) {
      std::array<uint64_t, 4> actual{};
      int a = assignment;
      bool compatible = true;
      for (int i = 0; i < 4; ++i) {
        actual[i] = a % 6 + 1;
        a /= 6;
        if (observed[i] && observed[i] != actual[i]) compatible = false;
      }
      if (!compatible) continue;
      uint64_t cross = 0;
      for (auto edge : edges) cross += actual[edge[0]] != actual[edge[1]];
      check(bounds.lower_numerator() <= cross);
      check(cross <= bounds.upper_numerator());
      if (!unknown) check(bounds.lower_numerator() == cross && bounds.upper_numerator() == cross);
      ++completions;
    }
  }
  SessionReuseBounds empty;
  check(empty.total() == 0);
  empty.add(0, 0);
  check(empty.lower_numerator() == 0 && empty.upper_numerator() == 1);
  std::printf("81 label patterns; %llu compatible completions passed\n",
              static_cast<unsigned long long>(completions));
}
