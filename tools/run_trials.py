"""Run serial ITCH benchmark trials and retain every result as JSON Lines."""

import argparse
import ctypes
import hashlib
import json
import os
from pathlib import Path
import platform
import subprocess
import sys


def pin_process():
    if sys.platform == "win32":
        kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        kernel.GetCurrentProcess.restype = ctypes.c_void_p
        kernel.GetProcessAffinityMask.argtypes = [
            ctypes.c_void_p, ctypes.POINTER(ctypes.c_size_t), ctypes.POINTER(ctypes.c_size_t)
        ]
        kernel.SetProcessAffinityMask.argtypes = [ctypes.c_void_p, ctypes.c_size_t]
        process = kernel.GetCurrentProcess()
        allowed, system = ctypes.c_size_t(), ctypes.c_size_t()
        if not kernel.GetProcessAffinityMask(process, ctypes.byref(allowed), ctypes.byref(system)):
            raise ctypes.WinError(ctypes.get_last_error())
        mask = allowed.value & -allowed.value
        if not kernel.SetProcessAffinityMask(process, mask):
            raise ctypes.WinError(ctypes.get_last_error())
        return mask.bit_length() - 1
    if hasattr(os, "sched_getaffinity"):
        cpu = min(os.sched_getaffinity(0))
        os.sched_setaffinity(0, {cpu})
        return cpu
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    parser.add_argument("capture", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--symbol", required=True)
    parser.add_argument("--begin", type=int, default=0)
    parser.add_argument("--count", type=int, required=True)
    parser.add_argument("--max-frames", type=int)
    parser.add_argument("--pairs", type=int, default=5)
    parser.add_argument("--reference-only", action="store_true")
    parser.add_argument("--scope", choices=("book", "replay", "both"), default="both")
    args = parser.parse_args()
    if args.begin < 0 or args.count <= 0 or args.pairs <= 0:
        parser.error("begin must be nonnegative and count and pairs must be positive")

    executable = args.executable.resolve(strict=True)
    capture = args.capture.resolve(strict=True)
    working_tree = Path(__file__).resolve().parents[1]
    sha = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=working_tree, text=True).strip()
    common = [str(executable), "--file", str(capture), "--symbol", args.symbol]
    if args.max_frames is not None:
        common += ["--max-frames", str(args.max_frames)]

    with args.output.open("x", encoding="utf-8") as output:
        def record(row):
            output.write(json.dumps(row) + "\n")
            output.flush()

        cpu = pin_process()
        capture_digest = hashlib.sha256()
        with capture.open("rb") as source:
            while chunk := source.read(8 * 1024 * 1024):
                capture_digest.update(chunk)

        record({"commit": sha, "cpu": cpu, "platform": platform.platform(),
                "processor": platform.processor(), "capture": str(capture),
                "capture_bytes": capture.stat().st_size, "capture_sha256": capture_digest.hexdigest(),
                "cache": "warmed by sequential read"})
        for trial in range(args.pairs):
            variants = ["reference"] if args.reference_only else ["reference", "optimized"]
            if trial % 2:
                variants.reverse()
            scopes = ("book", "replay") if args.scope == "both" else (args.scope,)
            for scope in scopes:
                for variant in variants:
                    mode = "bench" if scope == "book" else "replay"
                    command = common + ["--mode", mode, "--variant", variant]
                    if scope == "book":
                        command += ["--begin", str(args.begin), "--count", str(args.count)]
                    result = subprocess.check_output(command, text=True)
                    record({"trial": trial + 1, "scope": scope, "variant": variant,
                            "command": command, "result": json.loads(result)})


if __name__ == "__main__":
    main()
