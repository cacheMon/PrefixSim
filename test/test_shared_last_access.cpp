#include "../tools/shared_last_access.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <limits>
#include <random>
#include <vector>

static void check(bool value) {
  if (!value) std::abort();
}

int main() {
  using prefixsim::SharedLastAccess;
  using Record = SharedLastAccess::Record;
  std::mt19937_64 rng(20261213);
  constexpr size_t n = 257;
  SharedLastAccess shared;
  shared.ensure_block(n - 1);
  std::array<bool, n> seen{};
  std::array<Record, n> previous{};
  size_t distinct = 0;
  for (size_t request = 0; request < 2000; ++request) {
    const Record record{request % 3 == 0 ? 0 : rng(),
                        request % 7 == 0 ? 0 : rng(), double(request / 2)};
    shared.begin_request(record);
    const size_t length = rng() % 65;  // includes empty requests and duplicates
    for (size_t j = 0; j < length; ++j) {
      const auto block = rng() % n;
      const auto old = shared.touch(block);
      check(old.seen == seen[block]);
      if (old.seen) {
        check(old.record.session == previous[block].session);
        check(old.record.user == previous[block].user);
        check(old.record.time == previous[block].time);
      } else {
        ++distinct;
      }
      seen[block] = true;
      previous[block] = record;
    }
    shared.end_request();
    check(shared.slot_high_water() <= distinct + 1);
  }

  SharedLastAccess churn;
  churn.ensure_block(1);
  for (size_t i = 0; i < 100000; ++i) {
    churn.begin_request({std::numeric_limits<uint64_t>::max(), i, double(i)});
    const auto old = churn.touch(1);
    check(old.seen == (i != 0));
    if (i) check(old.record.user == i - 1);
    const auto duplicate = churn.touch(1);
    check(duplicate.seen && duplicate.record.user == i);
    churn.end_request();
  }
  check(churn.slot_high_water() == 2);
  return 0;
}
