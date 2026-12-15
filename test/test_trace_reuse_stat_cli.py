"""CLI regression tests for traceReuseStat (Python standard library only)."""
import json
import pathlib
import subprocess
import sys
import tempfile


def read_metrics(output):
    metrics = {}
    for line in output.splitlines():
        for token in line.split():
            if "=" in token:
                key, value = token.split("=", 1)
                metrics[key] = value
    return metrics


def run(exe, path, *args, succeed=True):
    command = [exe, str(path), "--format", "qwen-jsonl", *args]
    result = subprocess.run(
        command, check=False, text=True, stdout=subprocess.PIPE,
        stderr=subprocess.PIPE
    )
    if succeed != (result.returncode == 0):
        raise AssertionError(
            f"{command} returned {result.returncode}: "
            f"{result.stderr}\n{result.stdout}"
        )
    return read_metrics(result.stdout), result


def emit(path, rows):
    path.write_text(
        "".join(json.dumps(row, separators=(",", ":")) + "\n" for row in rows),
        encoding="utf8",
    )


def check_equal(actual, expected):
    if actual != expected:
        raise AssertionError(f"expected {expected!r}, got {actual!r}")


def main():
    if len(sys.argv) != 2:
        raise SystemExit("expected path to traceReuseStat executable")
    exe = sys.argv[1]

    with tempfile.TemporaryDirectory(prefix="prefix-reuse-") as root:
        root = pathlib.Path(root)
        trace = root / "tiny.jsonl"
        # Sparse raw IDs must not cause a dense allocation proportional to ID.
        ids = [2**51 + 7, 2**51 + 11]
        emit(trace, [
            {"timestamp": 1.0, "session_id": "A", "user_id": "u1", "hash_ids": ids},
            {"timestamp": 3.0, "session_id": "A", "user_id": "u1", "hash_ids": ids[:1]},
            {"timestamp": 5.0, "session_id": "B", "user_id": "u2", "hash_ids": ids},
            {"timestamp": 6.0, "session_id": "B", "user_id": "u2", "hash_ids": ids[:1]},
        ])
        for mode in ("raw", "prefix"):
            data, _ = run(exe, trace, "--block-id", mode, "--gap-hist")
            check_equal(data["block_accesses"], "6")
            check_equal(data["distinct_blocks"], "2")
            check_equal(data["reuse"], "4")
            check_equal(data["reuse_same_session"], "2")
            check_equal(data["reuse_cross_session"], "2")
            check_equal(data["reuse_session_unknown"], "0")
            check_equal(data["sigma_cross"], "0.5000")
            check_equal(data["gap_quantile_method"], "exact")
            check_equal(data["cross_session_gap_p50_s"], "2")
            check_equal(data["cross_session_gap_mean_s"], "3")
            check_equal(data["reuse_cross_user"], "2")
            check_equal(data["reuse_cross_user_share"], "0.5000")
            check_equal(data["gap_hist_le_2s"], "1")
            check_equal(data["gap_hist_le_4s"], "1")

        # The per-request export is intentionally simple and has one row per request.
        tsv = root / "per-request.tsv"
        run(exe, trace, "--block-id", "prefix", "--per-request-out", str(tsv))
        check_equal(len(tsv.read_text(encoding="utf8").splitlines()), 5)

        # Exact powers of two belong to the bucket named by that upper bound.
        boundary = root / "boundaries.jsonl"
        emit(boundary, [
            {"timestamp": 0.0, "session_id": "A", "hash_ids": [ids[0]]},
            {"timestamp": 1.0, "session_id": "B", "hash_ids": [ids[0]]},
            {"timestamp": 3.0, "session_id": "C", "hash_ids": [ids[0]]},
            {"timestamp": 7.0, "session_id": "D", "hash_ids": [ids[0]]},
        ])
        data, _ = run(exe, boundary, "--block-id", "raw", "--gap-hist")
        check_equal(data["gap_hist_le_1s"], "1")
        check_equal(data["gap_hist_le_2s"], "1")
        check_equal(data["gap_hist_le_4s"], "1")

        # Missing session labels are unknown, not a fabricated same-session reuse.
        missing = root / "missing-session.jsonl"
        emit(missing, [
            {"timestamp": 0.0, "hash_ids": [ids[0]]},
            {"timestamp": 1.0, "hash_ids": [ids[0]]},
        ])
        data, _ = run(exe, missing, "--block-id", "raw")
        check_equal(data["reuse"], "1")
        check_equal(data["reuse_session_unknown"], "1")
        check_equal(data["sigma_cross"], "n/a")
        check_equal(data["reuse_same_session_share"], "n/a")
        check_equal(data["reuse_cross_session_share"], "n/a")
        check_equal(data["cross_session_gap_p50_s"], "n/a")
        check_equal(data["reuse_cross_user_share"], "n/a")

        # Mixed known/missing session labels preserve counts but suppress a false aggregate.
        mixed = root / "mixed-session.jsonl"
        emit(mixed, [
            {"timestamp": 0.0, "session_id": "A", "hash_ids": [ids[0]]},
            {"timestamp": 1.0, "session_id": "B", "hash_ids": [ids[0]]},
            {"timestamp": 2.0, "hash_ids": [ids[0]]},
            {"timestamp": 3.0, "hash_ids": [ids[0]]},
            {"timestamp": 4.0, "session_id": "B", "hash_ids": [ids[0]]},
            {"timestamp": 5.0, "session_id": "B", "hash_ids": [ids[0]]},
        ])
        data, _ = run(exe, mixed, "--block-id", "raw")
        check_equal(data["reuse_same_session"], "1")
        check_equal(data["reuse_cross_session"], "1")
        check_equal(data["reuse_session_unknown"], "3")
        check_equal(data["sigma_cross"], "n/a")

        # No reuses means there is no session/user denominator to report.
        no_reuse = root / "no-reuse.jsonl"
        emit(no_reuse, [
            {"timestamp": 0.0, "session_id": "A", "user_id": "u1",
             "hash_ids": [ids[0]]},
        ])
        data, _ = run(exe, no_reuse, "--block-id", "raw")
        check_equal(data["reuse"], "0")
        check_equal(data["sigma_cross"], "n/a")
        check_equal(data["session_labels_complete"], "n/a")
        check_equal(data["reuse_cross_user_share"], "n/a")
        check_equal(data["user_labels_complete"], "n/a")

        # A misspelled block-ID mode must fail instead of silently choosing prefix mode.
        _, result = run(exe, trace, "--block-id", "prefx", succeed=False)
        if "unknown block-id mode" not in result.stderr:
            raise AssertionError("invalid --block-id was not diagnosed")

        # A larger sample exercises the bounded log histogram path.
        long_trace = root / "long.jsonl"
        emit(long_trace, (
            {"timestamp": float(i), "session_id": "A" if i % 2 else "B",
             "hash_ids": [ids[0]]}
            for i in range(6201)
        ))
        data, _ = run(exe, long_trace, "--block-id", "raw", "--gap-hist")
        check_equal(data["reuse_cross_session"], "6200")
        check_equal(data["gap_quantile_method"], "log_histogram")
        lower, upper = map(float, data["cross_gap_p50_interval_s"].split(","))
        if not (lower <= 1.0 <= upper and upper <= 1.016 * lower):
            raise AssertionError(f"bad quantile enclosure: {lower}, {upper}")

        # Sub-second gaps map to the first upper-bound bucket.
        subsecond = root / "subsecond.jsonl"
        emit(subsecond, [
            {"timestamp": 0.0, "session_id": "A", "hash_ids": [ids[0]]},
            {"timestamp": 0.1, "session_id": "B", "hash_ids": [ids[0]]},
        ])
        data, _ = run(exe, subsecond, "--block-id", "raw", "--gap-hist")
        check_equal(data["gap_hist_le_1s"], "1")

        # Exact quantile intervals survive CLI serialization.
        precise = root / "precise.jsonl"
        gap = 1.234567891234
        emit(precise, [
            {"timestamp": 0.0, "session_id": "A", "hash_ids": [ids[0]]},
            {"timestamp": gap, "session_id": "B", "hash_ids": [ids[0]]},
        ])
        data, _ = run(exe, precise, "--block-id", "raw")
        check_equal(
            tuple(map(float, data["cross_gap_p50_interval_s"].split(","))),
            (gap, gap),
        )

        # A backwards timestamp for a reused block is an input error.
        nonmonotone = root / "nonmonotone.jsonl"
        emit(nonmonotone, [
            {"timestamp": 3.0, "session_id": "A", "hash_ids": [ids[0]]},
            {"timestamp": 2.0, "session_id": "B", "hash_ids": [ids[0]]},
        ])
        _, result = run(exe, nonmonotone, "--block-id", "raw", succeed=False)
        if "nonmonotone" not in result.stderr:
            raise AssertionError("nonmonotone input was not distinguished")

    print("traceReuseStat CLI: reuse shares, missing labels, gap boundaries, sparse IDs and quantiles passed")


if __name__ == "__main__":
    main()
