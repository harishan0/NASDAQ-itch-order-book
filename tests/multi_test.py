"""Inline multi-symbol replay through the CLI with equal timestamps."""

import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from replay_test import LOCATE, OTHER_LOCATE, directory, frame, level, new_order, replay, replace


def main(executable):
    records = [
        directory(OTHER_LOCATE, b"OTHER"),
        directory(LOCATE, b"ACME"),
        directory(31, b"THIRD"),
        new_order(10, b"B", 100, 10000),
        new_order(10, b"S", 50, 11000, OTHER_LOCATE, b"F"),
        frame(b"X", LOCATE, struct.pack(">QI", 10, 10)),
        frame(b"D", OTHER_LOCATE, struct.pack(">Q", 10)),
        replace(10, 11, 20, 10200),
        frame(b"D", 31, struct.pack(">Q", 77)),
        frame(b"S", 0, b"C"),
    ]
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "fixture.itch"
        path.write_bytes(b"".join(records))

        def multi(*args, symbols="ACME,OTHER", success=True):
            process = subprocess.run([executable, "--file", str(path), "--symbols", symbols, *args],
                                     capture_output=True, text=True, timeout=10)
            assert (process.returncode == 0) == success, (process.stdout, process.stderr)
            return json.loads(process.stdout)

        result = multi("--checkpoint", "3", "--workers", "0")
        assert result["frames"] == 10 and result["mutations"] == 5
        assert result["irrelevant"] == 1 and result["stop"] == "boundary_eof"
        assert result["seconds"] is None and result["samples"] == 0
        assert result["worker_stats"][0]["applied"] == 5
        assert [point["frame"] for point in result["checkpoints"]] == [3, 6, 9]
        books = result["checkpoints"][1]["books"]
        assert books["ACME"]["bids"] == [level(10000, 90)]
        assert books["OTHER"]["asks"] == [level(11000, 50)]
        assert result["books"]["ACME"]["best_bid"] == level(10200, 20)
        assert result["books"]["OTHER"]["live_orders"] == 0
        for symbol, final in result["books"].items():
            assert replay(executable, path, "--validate", symbol=symbol)["snapshot"] == final
        profile = multi("--profile")
        assert profile["books"] == result["books"] and profile["samples"] == 5
        assert 0 <= profile["p50_ns"] <= profile["p95_ns"] <= profile["p99_ns"]
        bounded = multi("--max-frames", "6")
        assert bounded["books"] == books and bounded["stop"] == "frame_limit"
        assert bounded["p99_ns"] is None and bounded["seconds"] > 0
        for symbols in ("ACME,ACME", "ACME,", "ACME,MISSING"):
            assert multi(symbols=symbols, success=False)["errors"] == 1
        assert multi("--capacity", "0", success=False)["errors"] == 1
        path.write_bytes(b"".join(records) + records[6])
        error = multi(success=False)["error"]
        assert "frame 11 at byte" in error and "unknown order 10" in error


if __name__ == "__main__":
    main(sys.argv[1])
