"""Check sharded replay against inline books and run alternating throughput trials."""

import argparse
import ctypes
import hashlib
import json
import os
from pathlib import Path
import platform
import subprocess
import sys


VARIANTS = (0, 1, 2, 4)


def affinity():
    """Record the CPU set inherited by every child without changing it."""
    if hasattr(os, "sched_getaffinity"):
        return sorted(os.sched_getaffinity(0))
    if sys.platform == "win32":
        kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        kernel.GetCurrentProcess.restype = ctypes.c_void_p
        kernel.GetProcessAffinityMask.argtypes = [
            ctypes.c_void_p, ctypes.POINTER(ctypes.c_size_t), ctypes.POINTER(ctypes.c_size_t)
        ]
        allowed, system = ctypes.c_size_t(), ctypes.c_size_t()
        if kernel.GetProcessAffinityMask(kernel.GetCurrentProcess(), ctypes.byref(allowed),
                                         ctypes.byref(system)):
            return [i for i in range(allowed.value.bit_length()) if allowed.value & (1 << i)]
    return None


def digest(value):
    data = json.dumps(value, sort_keys=True, separators=(",", ":")).encode()
    return hashlib.sha256(data).hexdigest()


def schedule(pairs, checkpoint):
    for workers in VARIANTS:
        yield "verify", 0, workers, ["--checkpoint", str(checkpoint)]
    for workers in VARIANTS:
        yield "profile", 0, workers, ["--profile"]
    for trial in range(1, pairs + 1):
        for workers in VARIANTS if trial % 2 else reversed(VARIANTS):
            yield "timed", trial, workers, []


def check_result(result, workers, symbols):
    counts = [worker["applied"] for worker in result["worker_stats"]]
    if len(counts) != max(1, workers) or sum(counts) != result["mutations"]:
        raise ValueError(f"worker totals disagree with mutations: {counts}")
    if result["errors"] or set(result["books"]) != symbols:
        raise ValueError("replay errors or missing selected symbols")
    if sum(book["mutations"] for book in result["books"].values()) != result["mutations"]:
        raise ValueError("symbol totals disagree with mutations")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    parser.add_argument("capture", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--symbols", required=True)
    parser.add_argument("--max-frames", type=int)
    parser.add_argument("--pairs", type=int, default=5)
    parser.add_argument("--capacity", type=int, default=1024)
    parser.add_argument("--checkpoint", type=int, default=500_000)
    args = parser.parse_args()
    if min(args.pairs, args.capacity, args.checkpoint) <= 0:
        parser.error("pairs, capacity and checkpoint must be positive")
    if args.max_frames is not None and args.max_frames <= 0:
        parser.error("max-frames must be positive")

    executable = args.executable.resolve(strict=True)
    capture = args.capture.resolve(strict=True)
    tree = Path(__file__).resolve().parents[1]
    commit = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=tree, text=True).strip()
    symbols = set(args.symbols.split(","))
    common = [str(executable), "--file", str(capture), "--symbols", args.symbols,
              "--capacity", str(args.capacity)]
    if args.max_frames is not None:
        common += ["--max-frames", str(args.max_frames)]

    with args.output.open("x", encoding="utf-8") as output:
        def record(row):
            output.write(json.dumps(row) + "\n")
            output.flush()

        with capture.open("rb") as stream:
            capture_hash = hashlib.file_digest(stream, "sha256").hexdigest()
        record({"commit": commit, "platform": platform.platform(), "processor": platform.processor(),
                "affinity": affinity(), "capture": str(capture), "capture_bytes": capture.stat().st_size,
                "capture_sha256": capture_hash, "cache": "warmed by sequential read",
                "symbols": args.symbols.split(","), "pairs": args.pairs})

        reference = None
        for phase, trial, workers, flags in schedule(args.pairs, args.checkpoint):
            command = common + ["--workers", str(workers)] + flags
            run = subprocess.run(command, text=True, stdout=subprocess.PIPE)
            row = {"phase": phase, "trial": trial, "workers": workers, "command": command}
            if run.returncode:
                record({**row, "exit_code": run.returncode, "stdout": run.stdout})
                run.check_returncode()
            result = json.loads(run.stdout)
            check_result(result, workers, symbols)
            if phase == "verify":
                if workers == 0:
                    reference = result.copy()
                for key in ("checkpoints", "books"):
                    if result[key] != reference[key]:
                        raise ValueError(f"{workers} workers differ from inline {key}")
                result["checkpoint_count"] = len(result["checkpoints"])
                result["checkpoint_sha256"] = digest(result.pop("checkpoints"))
                result["books_sha256"] = digest(result.pop("books"))
            else:
                # Timed and profile snapshots may contain only the first few levels.
                for symbol, book in result["books"].items():
                    expected = reference["books"][symbol].copy()
                    for side in ("bids", "asks"):
                        expected[side] = expected[side][:len(book[side])]
                    if book != expected:
                        raise ValueError(f"{workers} workers differ from inline state for {symbol}")
            for key in ("frames", "mutations", "errors"):
                if result[key] != reference[key]:
                    raise ValueError(f"{workers} workers differ from inline {key}")
            record({**row, "result": result})


if __name__ == "__main__":
    main()
