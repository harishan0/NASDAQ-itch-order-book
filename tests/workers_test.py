"""Replay interleaved equal-timestamp updates through bounded queues."""

import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from replay_test import LOCATE, OTHER_LOCATE, directory, frame, new_order, replace


def main(executable):
    header = directory(LOCATE, b"ACME") + directory(OTHER_LOCATE, b"OTHER")
    records = []
    for order in range(1, 257):
        records.extend([
            new_order(order, b"B", 10, 10000),
            new_order(order, b"S", 6, 10100, OTHER_LOCATE),
            replace(order, order + 1000, 5, 9900),
            frame(b"X", LOCATE, struct.pack(">QI", order + 1000, 1)),
            frame(b"D", OTHER_LOCATE, struct.pack(">Q", order)),
        ])
    wire = header + b"".join(records)
    with tempfile.TemporaryDirectory() as folder:
        path = Path(folder) / "workers.itch"

        def run(workers, *flags, capacity=1, success=True):
            process = subprocess.run(
                [executable, "--file", str(path), "--symbols", "ACME,OTHER",
                 "--workers", str(workers), "--capacity", str(capacity), *flags],
                text=True, capture_output=True, timeout=10,
            )
            assert (process.returncode == 0) == success, (process.stdout, process.stderr)
            return json.loads(process.stdout)

        for suffix in (b"", b"\0\0"):
            path.write_bytes(wire + suffix)
            expected = run(0, "--checkpoint", "127")
            for workers in (1, 2, 4):
                for _ in range(2):
                    result = run(workers, "--checkpoint", "127")
                    for key in ("books", "checkpoints", "frames", "mutations", "stop", "errors"):
                        assert result[key] == expected[key], key
                    stats = result["worker_stats"]
                    assert sum(worker["applied"] for worker in stats) == len(records)
                    assert max(worker["high_water"] for worker in stats) == 1
                    assert all(worker["wait_ns"] == 0 for worker in stats)
                    if workers > 1:
                        assert [s["applied"] for s in stats] == [768, 512] + [0] * (workers - 2)
                queued = run(workers, capacity=2048)
                assert queued["books"] == expected["books"]
                assert queued["session_complete"] == bool(suffix)
                for capacity in (7, 37, 65):
                    result = run(workers, "--checkpoint", "127", capacity=capacity)
                    assert result["books"] == expected["books"]
                    assert result["checkpoints"] == expected["checkpoints"]
                    assert all(s["high_water"] <= capacity for s in result["worker_stats"])
                    assert sum(s["applied"] for s in result["worker_stats"]) == len(records)

        profiled = run(1, "--profile")
        assert profiled["samples"] == len(records)
        assert profiled["worker_stats"][0]["wait_ns"] > 0
        assert profiled["books"] == expected["books"]

        invalid_delete = frame(b"D", LOCATE, struct.pack(">Q", 99999))
        path.write_bytes(header + invalid_delete)
        assert "unknown order 99999" in run(4, capacity=37, success=False)["error"]
        for capacity in (1, 37, 2048):
            for workers in (1, 4):
                path.write_bytes(header + invalid_delete + b"".join(records))
                error = run(workers, capacity=capacity, success=False)
                assert "unknown order 99999" in error["error"]
                assert f"frame 3 at byte {len(header)}" in error["error"]
                path.write_bytes(wire + b"\0")
                error = run(workers, capacity=capacity, success=False)
                assert "truncated two-byte frame length" in error["error"]
                assert f"frame {len(records) + 3} at byte {len(wire)}" in error["error"]


if __name__ == "__main__":
    main(sys.argv[1])
