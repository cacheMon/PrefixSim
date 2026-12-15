// traceReuseStat -- one-pass descriptive reuse-locality statistics.
//
// sigma_cross is the fraction of observed reuses that cross session boundaries.
// It describes a trace; it does not predict an eviction-policy ranking. Cache
// capacity, access order, pinned blocks, and compute costs still require a
// separate simulation.
//
// Usage:
//   traceReuseStat <trace> [--block-id prefix|raw] [--format lcp|qwen-jsonl]
//                            [--gap-hist] [--per-request-out FILE]

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <limits>
#include <string>
#include <unordered_map>
#include <vector>

#include "trace.hpp"

namespace {

struct Args {
  std::string trace;
  prefixsim::BlockIdMode block_id = prefixsim::BlockIdMode::kPrefix;
  bool have_format = false;
  prefixsim::TraceFormat format = prefixsim::TraceFormat::kLcp;
  bool gap_hist = false;
  std::string per_request_out;
};

void usage(const char* argv0) {
  std::fprintf(stderr,
               "usage: %s <trace> [--block-id prefix|raw] "
               "[--format lcp|qwen-jsonl] [--gap-hist] "
               "[--per-request-out FILE]\n",
               argv0);
}

struct LastAccess {
  uint64_t session = 0;
  uint64_t user = 0;
  double timestamp = 0.0;
  bool seen = false;
};

// Exact for small samples; larger samples use a compact log histogram.
// The main histogram spans sub-microsecond gaps through multi-month gaps.
// Out-of-range values retain exact min/max bounds instead of being clamped.
class GapSummary {
 public:
  struct Estimate {
    bool valid = false;
    bool exact = false;
    double value = 0.0;
    double lower = 0.0;
    double upper = 0.0;
  };

  static constexpr size_t kExactLimit = 4096;
  static constexpr int kPartsPerOctave = 64;
  static constexpr int kMinExponent = -20;
  static constexpr int kMaxExponent = 23;
  static constexpr size_t kBinCount =
      static_cast<size_t>(kMaxExponent - kMinExponent + 1) *
      kPartsPerOctave;
  static constexpr int kCoarseBinCount = 24;
  static constexpr double kMinGap = 0x1p-21;
  static constexpr double kMaxGap = 0x1p23;

  GapSummary() : bins_(kBinCount, 0), coarse_(kCoarseBinCount, 0) {
    exact_.reserve(kExactLimit);
  }

  bool add(double gap) {
    if (!std::isfinite(gap) || gap < 0.0 ||
        total_ == std::numeric_limits<uint64_t>::max()) {
      return false;
    }
    ++total_;
    if (exact_.size() < kExactLimit) exact_.push_back(gap);

    if (gap == 0.0) {
      ++zero_;
      ++coarse_[0];
      return true;
    }

    int coarse = 0;
    if (gap > 1.0) {
      coarse = static_cast<int>(std::ceil(std::log2(gap)));
    }
    coarse = std::max(0, std::min(kCoarseBinCount - 1, coarse));
    ++coarse_[static_cast<size_t>(coarse)];

    if (gap < kMinGap) {
      ++underflow_;
      underflow_min_ = std::min(underflow_min_, gap);
      underflow_max_ = std::max(underflow_max_, gap);
      return true;
    }
    if (gap >= kMaxGap) {
      ++overflow_;
      overflow_min_ = std::min(overflow_min_, gap);
      overflow_max_ = std::max(overflow_max_, gap);
      return true;
    }

    int exponent = 0;
    const double fraction = std::frexp(gap, &exponent);
    if (exponent < kMinExponent || exponent > kMaxExponent) return false;
    int part = static_cast<int>(
        (fraction * 2.0 - 1.0) * kPartsPerOctave);
    part = std::max(0, std::min(kPartsPerOctave - 1, part));
    const size_t index =
        static_cast<size_t>(exponent - kMinExponent) * kPartsPerOctave +
        static_cast<size_t>(part);
    ++bins_[index];
    return true;
  }

  Estimate percentile(double p) const {
    if (total_ == 0 || !std::isfinite(p) || p < 0.0 || p > 1.0) {
      return {};
    }
    if (total_ <= kExactLimit) {
      std::vector<double> values = exact_;
      std::sort(values.begin(), values.end());
      const size_t rank = static_cast<size_t>(
          p * static_cast<double>(values.size() - 1));
      const double value = values[rank];
      return {true, true, value, value, value};
    }

    uint64_t rank = static_cast<uint64_t>(
        static_cast<long double>(p) * (total_ - 1));
    if (rank < zero_) return {true, false, 0.0, 0.0, 0.0};
    rank -= zero_;

    if (rank < underflow_) {
      return {true, false, midpoint(underflow_min_, underflow_max_),
              underflow_min_, underflow_max_};
    }
    rank -= underflow_;

    for (size_t i = 0; i < bins_.size(); ++i) {
      if (rank < bins_[i]) {
        const int exponent =
            kMinExponent + static_cast<int>(i / kPartsPerOctave);
        const int part = static_cast<int>(i % kPartsPerOctave);
        const double lower = std::ldexp(
            1.0 + static_cast<double>(part) / kPartsPerOctave,
            exponent - 1);
        const double upper = std::ldexp(
            1.0 + static_cast<double>(part + 1) / kPartsPerOctave,
            exponent - 1);
        return {true, false, midpoint(lower, upper), lower, upper};
      }
      rank -= bins_[i];
    }

    if (rank < overflow_) {
      return {true, false, midpoint(overflow_min_, overflow_max_),
              overflow_min_, overflow_max_};
    }
    return {};
  }

  uint64_t coarse_count(int i) const {
    return coarse_.at(static_cast<size_t>(i));
  }

 private:
  static double midpoint(double lower, double upper) {
    return lower + (upper - lower) / 2.0;
  }

  std::vector<uint64_t> bins_;
  std::vector<uint64_t> coarse_;
  std::vector<double> exact_;
  uint64_t total_ = 0;
  uint64_t zero_ = 0;
  uint64_t underflow_ = 0;
  uint64_t overflow_ = 0;
  double underflow_min_ = std::numeric_limits<double>::infinity();
  double underflow_max_ = 0.0;
  double overflow_min_ = std::numeric_limits<double>::infinity();
  double overflow_max_ = 0.0;
};

void print_estimate(const char* key, const GapSummary::Estimate& estimate) {
  if (!estimate.valid) {
    std::printf("%s=n/a\n", key);
  } else {
    std::printf("%s=%.17g\n", key, estimate.value);
  }
}

void print_interval(const char* key, const GapSummary::Estimate& estimate) {
  if (!estimate.valid) {
    std::printf("%s=n/a\n", key);
  } else {
    std::printf("%s=%.17g,%.17g\n", key, estimate.lower, estimate.upper);
  }
}

}  // namespace

int main(int argc, char** argv) {
  Args args;
  if (argc < 2) {
    usage(argv[0]);
    return 2;
  }
  args.trace = argv[1];

  for (int i = 2; i < argc; ++i) {
    if (!std::strcmp(argv[i], "--block-id")) {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "--block-id requires prefix or raw\n");
        return 2;
      }
      const std::string mode = argv[++i];
      if (mode == "prefix") {
        args.block_id = prefixsim::BlockIdMode::kPrefix;
      } else if (mode == "raw") {
        args.block_id = prefixsim::BlockIdMode::kRaw;
      } else {
        std::fprintf(stderr, "unknown block-id mode: %s\n", mode.c_str());
        return 2;
      }
    } else if (!std::strcmp(argv[i], "--format")) {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "--format requires lcp or qwen-jsonl\n");
        return 2;
      }
      const std::string format = argv[++i];
      if (!prefixsim::parse_trace_format(format, args.format)) {
        std::fprintf(stderr, "unknown format: %s\n", format.c_str());
        return 2;
      }
      args.have_format = true;
    } else if (!std::strcmp(argv[i], "--gap-hist")) {
      args.gap_hist = true;
    } else if (!std::strcmp(argv[i], "--per-request-out")) {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "--per-request-out requires a file path\n");
        return 2;
      }
      args.per_request_out = argv[++i];
    } else {
      usage(argv[0]);
      return 2;
    }
  }

  const prefixsim::TraceFormat format =
      args.have_format ? args.format
                       : prefixsim::guess_trace_format(args.trace);
  std::string error;
  auto reader = prefixsim::open_trace(args.trace, format, args.block_id, error);
  if (!reader) {
    std::fprintf(stderr, "open %s: %s\n", args.trace.c_str(), error.c_str());
    return 1;
  }

  std::vector<LastAccess> dense_state(1);
  std::unordered_map<obj_id_t, LastAccess> sparse_state;

  uint64_t requests = 0;
  uint64_t accesses = 0;
  uint64_t distinct = 0;
  uint64_t first_touch = 0;
  uint64_t reuse = 0;
  uint64_t same_session = 0;
  uint64_t cross_session = 0;
  uint64_t unknown_session = 0;
  uint64_t cross_user = 0;
  uint64_t unknown_user = 0;
  long double cross_gap_sum = 0.0L;

  GapSummary same_gaps;
  GapSummary cross_gaps;

  FILE* per_request = nullptr;
  if (!args.per_request_out.empty()) {
    per_request = std::fopen(args.per_request_out.c_str(), "w");
    if (!per_request) {
      std::fprintf(stderr, "cannot write %s\n",
                   args.per_request_out.c_str());
      return 1;
    }
    std::fprintf(per_request,
                 "req\ttime_us\tsession\tuser\tn_blocks\tfirst\t"
                 "same_sess\tcross_sess\tunknown_sess\treuse_share\n");
  }

  prefixsim::Request request;
  while (reader->next(request)) {
    if (!std::isfinite(request.timestamp)) {
      std::fprintf(stderr, "nonfinite request timestamp\n");
      if (per_request) std::fclose(per_request);
      return 1;
    }
    ++requests;

    if (args.block_id == prefixsim::BlockIdMode::kPrefix &&
        !request.blocks.empty()) {
      obj_id_t largest = 0;
      for (obj_id_t id : request.blocks) largest = std::max(largest, id);
      if (static_cast<uint64_t>(largest) >=
          static_cast<uint64_t>(std::numeric_limits<size_t>::max())) {
        std::fprintf(stderr, "prefix-id allocation would overflow size_t\n");
        if (per_request) std::fclose(per_request);
        return 1;
      }
      const size_t required = static_cast<size_t>(largest) + 1;
      if (required > dense_state.max_size()) {
        std::fprintf(stderr, "prefix-id state exceeds vector max_size\n");
        if (per_request) std::fclose(per_request);
        return 1;
      }
      if (required > dense_state.size()) {
        try {
          dense_state.resize(required);
        } catch (const std::exception& exception) {
          std::fprintf(stderr, "cannot allocate prefix-id state: %s\n",
                       exception.what());
          if (per_request) std::fclose(per_request);
          return 1;
        }
      }
    }

    uint64_t request_first = 0;
    uint64_t request_same = 0;
    uint64_t request_cross = 0;
    uint64_t request_unknown = 0;
    uint64_t request_reuse = 0;

    for (obj_id_t id : request.blocks) {
      LastAccess* previous = nullptr;
      if (args.block_id == prefixsim::BlockIdMode::kPrefix) {
        previous = &dense_state[static_cast<size_t>(id)];
      } else {
        previous = &sparse_state[id];
      }

      ++accesses;
      if (!previous->seen) {
        ++distinct;
        ++first_touch;
        ++request_first;
      } else {
        ++reuse;
        ++request_reuse;

        const double gap = request.timestamp - previous->timestamp;
        if (!std::isfinite(gap) || gap < 0.0) {
          std::fprintf(stderr, "nonmonotone/nonfinite reuse gap\n");
          if (per_request) std::fclose(per_request);
          return 1;
        }

        if (request.session == 0 || previous->session == 0) {
          ++unknown_session;
          ++request_unknown;
        } else if (request.session == previous->session) {
          ++same_session;
          ++request_same;
          if (!same_gaps.add(gap)) {
            std::fprintf(stderr, "invalid same-session reuse gap\n");
            if (per_request) std::fclose(per_request);
            return 1;
          }
        } else {
          ++cross_session;
          ++request_cross;
          if (!cross_gaps.add(gap)) {
            std::fprintf(stderr, "invalid cross-session reuse gap\n");
            if (per_request) std::fclose(per_request);
            return 1;
          }
          cross_gap_sum += gap;
        }

        if (request.user == 0 || previous->user == 0) {
          ++unknown_user;
        } else if (request.user != previous->user) {
          ++cross_user;
        }
      }

      previous->session = request.session;
      previous->user = request.user;
      previous->timestamp = request.timestamp;
      previous->seen = true;
    }

    if (per_request) {
      const double block_count = static_cast<double>(request.blocks.size());
      const double reuse_share =
          block_count > 0 ? request_reuse / block_count : 0.0;
      std::fprintf(
          per_request,
          "%lld\t%.0f\t%llu\t%llu\t%zu\t%llu\t%llu\t%llu\t%llu\t%.4f\n",
          static_cast<long long>(request.index), request.timestamp * 1e6,
          static_cast<unsigned long long>(request.session),
          static_cast<unsigned long long>(request.user), request.blocks.size(),
          static_cast<unsigned long long>(request_first),
          static_cast<unsigned long long>(request_same),
          static_cast<unsigned long long>(request_cross),
          static_cast<unsigned long long>(request_unknown), reuse_share);
    }
  }

  if (per_request) std::fclose(per_request);

  const bool session_labels_complete = reuse > 0 && unknown_session == 0;
  const bool user_labels_complete = reuse > 0 && unknown_user == 0;
  const auto cross50 = cross_gaps.percentile(0.50);
  const auto cross90 = cross_gaps.percentile(0.90);
  const auto same50 = same_gaps.percentile(0.50);

  std::printf("trace=%s\n", args.trace.c_str());
  std::printf("format=%s block_id=%s\n", reader->format_name(),
              args.block_id == prefixsim::BlockIdMode::kPrefix ? "prefix"
                                                               : "raw");
  std::printf("requests=%llu\n", static_cast<unsigned long long>(requests));
  std::printf("block_accesses=%llu\n",
              static_cast<unsigned long long>(accesses));
  std::printf("distinct_blocks=%llu\n",
              static_cast<unsigned long long>(distinct));
  std::printf("first_touch=%llu first_touch_share=%.4f\n",
              static_cast<unsigned long long>(first_touch),
              accesses ? static_cast<double>(first_touch) / accesses : 0.0);
  std::printf("reuse=%llu reuse_share=%.4f\n",
              static_cast<unsigned long long>(reuse),
              accesses ? static_cast<double>(reuse) / accesses : 0.0);
  std::printf("reuse_same_session=%llu\n",
              static_cast<unsigned long long>(same_session));
  std::printf("reuse_cross_session=%llu\n",
              static_cast<unsigned long long>(cross_session));
  std::printf("reuse_session_unknown=%llu\n",
              static_cast<unsigned long long>(unknown_session));

  if (session_labels_complete) {
    std::printf("reuse_same_session_share=%.4f\n",
                static_cast<double>(same_session) / reuse);
    std::printf("reuse_cross_session_share=%.4f\n",
                static_cast<double>(cross_session) / reuse);
    std::printf("sigma_cross=%.4f\n",
                static_cast<double>(cross_session) / reuse);
  } else {
    std::printf("reuse_same_session_share=n/a\n");
    std::printf("reuse_cross_session_share=n/a\n");
    std::printf("sigma_cross=n/a\n");
  }
  std::printf("session_labels_complete=%s\n",
              reuse == 0 ? "n/a" : session_labels_complete ? "true" : "false");

  std::printf("reuse_cross_user=%llu\n",
              static_cast<unsigned long long>(cross_user));
  std::printf("reuse_user_unknown=%llu\n",
              static_cast<unsigned long long>(unknown_user));
  if (user_labels_complete) {
    std::printf("reuse_cross_user_share=%.4f\n",
                static_cast<double>(cross_user) / reuse);
  } else {
    std::printf("reuse_cross_user_share=n/a\n");
  }
  std::printf("user_labels_complete=%s\n",
              reuse == 0 ? "n/a" : user_labels_complete ? "true" : "false");

  if (cross_session > 0) {
    std::printf("cross_session_gap_mean_s=%.17Lg\n",
                cross_gap_sum / cross_session);
  } else {
    std::printf("cross_session_gap_mean_s=n/a\n");
  }
  print_estimate("cross_session_gap_p50_s", cross50);
  print_estimate("cross_session_gap_p90_s", cross90);
  print_estimate("same_session_gap_p50_s", same50);
  print_interval("cross_gap_p50_interval_s", cross50);
  print_interval("cross_gap_p90_interval_s", cross90);
  print_interval("same_gap_p50_interval_s", same50);

  const bool any_quantile = cross50.valid || cross90.valid || same50.valid;
  const bool all_exact =
      (!cross50.valid || cross50.exact) &&
      (!cross90.valid || cross90.exact) &&
      (!same50.valid || same50.exact);
  std::printf("gap_quantile_method=%s\n",
              !any_quantile ? "n/a" : all_exact ? "exact" : "log_histogram");

  if (args.gap_hist) {
    for (int i = 0; i < GapSummary::kCoarseBinCount; ++i) {
      std::printf("gap_hist_le_%.0fs=%llu\n", std::ldexp(1.0, i),
                  static_cast<unsigned long long>(cross_gaps.coarse_count(i)));
    }
  }

  return 0;
}
