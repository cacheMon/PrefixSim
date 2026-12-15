# Reuse locality

`traceReuseStat` makes one forward pass over a PrefixSim trace and reports
first-touch, reuse, session-locality, user-locality, and reuse-gap statistics.

`sigma_cross` is the fraction of reuses whose previous and current accessors
have different, known session IDs. It is a descriptive trace statistic, not a
prediction of eviction-policy ranking: cache capacity, access order, pinned
blocks, and compute costs still require simulation.

## Output semantics

- `reuse_share` is reuse accesses divided by all block accesses.
- `reuse_same_session_share`, `reuse_cross_session_share`, and
  `sigma_cross` use all reuses as the denominator, but are reported as
  `n/a` if any reuse has a missing session label. The raw known-same,
  known-cross, and unknown counts remain available.
- `reuse_cross_user_share` uses all reuses as the denominator and is
  reported as `n/a` if any reuse lacks either user label.
- Same/cross-session gap summaries include only reuses whose two session
  labels are present. If there are no observed gaps, the quantile is `n/a`.
- `--gap-hist` emits non-cumulative upper-bound buckets: `le_1s` covers
  gaps up to and including 1 second, `le_2s` covers gaps greater than 1 and
  up to 2 seconds, and so on. Exact powers of two belong to their matching
  bucket.

## Quantiles and memory

Gap quantiles are exact through 4,096 observations. Larger samples use a
fixed log histogram with 64 subdivisions per octave over roughly 0.48
microseconds to 97 days. Values outside that range are retained as an
underflow/overflow group with observed min/max bounds, so the reported
interval still encloses the selected value. The two summaries use about
110 KiB including their bounded exact samples.

Last-access state grows with the number of distinct block IDs. Prefix IDs use
a dense vector; raw IDs use a sparse hash map. Use `--block-id raw` only when
the input IDs are already prefix-unique (for example, suitable Qwen JSONL
traces). A misspelled mode is an error, not a fallback.

## Usage

```sh
cmake -G Ninja -B build
ninja -C build traceReuseStat
./build/bin/traceReuseStat traces/example.lcp.zst --gap-hist
./build/bin/traceReuseStat traces/example.jsonl --block-id raw \
  --format qwen-jsonl --per-request-out request-locality.tsv
```
