"""Hand-checked BinaryFILE fixtures exercised through the built executable."""

import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


TIMESTAMP = 0x123456789ABC
LOCATE = 42
OTHER_LOCATE = 211


def frame(message_type, locate, body):
    header = struct.pack(">cHH", message_type, locate, 0) + TIMESTAMP.to_bytes(6, "big")
    return struct.pack(">H", len(header) + len(body)) + header + body


def directory(locate, symbol):
    return frame(b"R", locate, symbol.ljust(8) + bytes(20))


def new_order(order, side, quantity, price, locate=LOCATE, kind=b"A"):
    symbol = b"ACME" if locate == LOCATE else b"OTHER"
    body = struct.pack(">QcI8sI", order, side, quantity, symbol.ljust(8), price)
    return frame(kind, locate, body + (b"MPID" if kind == b"F" else b""))


def replace(old, new, quantity, price):
    return frame(b"U", LOCATE, struct.pack(">QQII", old, new, quantity, price))


def replay(executable, capture, *options, success=True, symbol="ACME"):
    process = subprocess.run(
        [executable, "--file", str(capture), "--symbol", symbol, *options],
        capture_output=True, text=True, check=False,
    )
    assert (process.returncode == 0) == success, (process.stderr, process.stdout)
    return json.loads(process.stdout)


def level(price, quantity):
    return {"price": price, "quantity": quantity}


def order_digest(*orders):
    value = 14695981039346656037
    for order in sorted(orders):
        for byte in struct.pack("<QBIQ", *order):
            value = ((value ^ byte) * 1099511628211) % (1 << 64)
    return f"{value:016x}"


def main(executable):
    records = [
        frame(b"S", 0, b"O"),
        directory(LOCATE, b"ACME"),
        directory(OTHER_LOCATE, b"OTHER"),
        new_order(10, b"B", 100, 1_000_000),
        new_order(20, b"S", 90, 1_020_000, kind=b"F"),
        new_order(10, b"S", 500, 900_000, locate=OTHER_LOCATE),
        new_order(11, b"B", 70, 1_010_000),
        frame(b"E", LOCATE, struct.pack(">QIQ", 11, 30, 100)),
        frame(b"C", LOCATE, struct.pack(">QIQcI", 11, 40, 101, b"Y", 1_005_000)),
        frame(b"X", LOCATE, struct.pack(">QI", 20, 20)),
        replace(20, 21, 60, 1_020_000),
        replace(21, 22, 55, 1_025_000),
        frame(b"P", LOCATE, struct.pack(">QcI8sIQ", 22, b"S", 55, b"ACME    ", 1_025_000, 102)),
        frame(b"Q", LOCATE, struct.pack(">Q8sIQc", 1000, b"ACME    ", 1_025_000, 103, b"O")),
        frame(b"D", LOCATE, struct.pack(">Q", 10)),
        frame(b"S", 0, b"C"),
    ]
    wire = b"".join(records)
    terminator = b"\0\0"
    with tempfile.TemporaryDirectory() as directory_path:
        capture = Path(directory_path) / "fixture with spaces.itch"
        capture.write_bytes(wire + terminator)
        result = replay(executable, capture, "--validate", "--checkpoint", "2")
        assert (result["frames"], result["mutations"], result["irrelevant"], result["skipped"]) == (16, 9, 1, 2)
        assert result["session_complete"] and result["stop"] == "terminator" and result["errors"] == 0
        assert result["locate"] == LOCATE and result["system_events"] == {"O": 1, "C": 1}
        assert result["directories"] == 2
        assert result["feed_mutation_mix"] == {"A": 2, "F": 1, "E": 1, "C": 1, "X": 1, "U": 2, "D": 1}
        assert result["irrelevant_mix"] == {"A": 1} and result["skipped_mix"] == {"P": 1, "Q": 1}
        assert result["peak_live_orders"] == 3 and result["frames_per_sec"] is None
        assert result["snapshot"]["best_bid"] is None and result["snapshot"]["best_ask"] == level(1_025_000, 55)
        assert result["snapshot"]["order_digest"] == order_digest((22, 1, 1_025_000, 55))
        checkpoints = result["checkpoints"]
        assert [checkpoint["mutations"] for checkpoint in checkpoints] == [2, 4, 6, 8]
        assert checkpoints[1]["bids"] == [level(1_010_000, 40), level(1_000_000, 100)]
        assert checkpoints[2]["bids"] == [level(1_000_000, 100)]
        assert checkpoints[2]["asks"] == [level(1_020_000, 70)]
        assert checkpoints[3]["asks"] == [level(1_025_000, 55)]

        timed = replay(executable, capture, "--variant", "reference")
        assert timed["frames_per_sec"] > 0 and timed["mutations_per_sec"] > 0
        assert timed["snapshot"] == result["snapshot"]
        pre_directory = replay(executable, capture, "--max-frames", "1")
        assert pre_directory["stop"] == "frame_limit" and pre_directory["locate"] is None
        assert pre_directory["frames"] == 1 and not pre_directory["session_complete"]
        prefix = replay(executable, capture, "--max-frames", "13")
        assert prefix["stop"] == "frame_limit" and prefix["frames"] == 13
        assert prefix["snapshot"]["order_digest"] == checkpoints[3]["order_digest"]
        other = replay(executable, capture, symbol="OTHER")
        assert other["locate"] == OTHER_LOCATE and other["mutations"] == 1
        assert other["snapshot"]["asks"] == [level(900_000, 500)]

        bench = replay(executable, capture, "--mode", "bench", "--begin", "3", "--count", "4")
        assert (bench["begin"], bench["samples"], bench["frames"], bench["mutations"]) == (3, 4, 11, 7)
        assert (bench["first_frame"], bench["last_frame"]) == (8, 11)
        assert bench["first_timestamp_ns"] == bench["last_timestamp_ns"] == TIMESTAMP
        assert bench["stop"] == "mutation_limit" and bench["peak_live_orders"] == 3
        assert bench["mutation_mix"] == {"E": 1, "C": 1, "X": 1, "U": 1}
        assert 0 <= bench["p50_ns"] <= bench["p95_ns"] <= bench["p99_ns"]
        assert bench["timer_overhead_p50_ns"] >= 0 and bench["updates_per_sec"] > 0
        assert bench["snapshot"]["order_digest"] == order_digest((10, 0, 1_000_000, 100), (21, 1, 1_020_000, 60))
        short = replay(executable, capture, "--mode", "bench", "--begin", "3", "--count", "7", success=False)
        assert short["errors"] == 1 and "requested mutation window" in short["error"]

        missing = replay(executable, capture, success=False, symbol="MISSING")
        assert missing["errors"] == 1 and "no stock directory" in missing["error"]
        capture.write_bytes(wire)
        eof = replay(executable, capture)
        assert eof["stop"] == "boundary_eof" and not eof["session_complete"] and eof["errors"] == 0

        for suffix, reason in [
            (b"\0", "truncated two-byte frame length"),
            (b"\0\x0cS", "truncated frame payload"),
            (frame(b"D", LOCATE, b"wrong"), "payload length"),
            (frame(b"D", LOCATE, struct.pack(">Q", 999)), "type D, order 999: unknown order"),
            (new_order(22, b"S", 55, 1_025_000), "type A, order 22: duplicate live order"),
            (replace(22, 23, 0, 1_025_000), "type U, order 22: zero quantity"),
            (terminator + b"\0", "trailing data"),
        ]:
            capture.write_bytes(wire + suffix)
            malformed = replay(executable, capture, success=False)
            assert malformed["errors"] == 1 and not malformed["session_complete"]
            assert f"frame 17 at byte {len(wire)}" in malformed["error"], malformed
            assert reason in malformed["error"], malformed


if __name__ == "__main__":
    main(sys.argv[1])
