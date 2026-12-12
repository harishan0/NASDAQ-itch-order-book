# Nasdaq replay and book-update experiment

## Input and correctness

The [capture manifest](captures.json) identifies the first 256 MiB of gzip data from each Nasdaq sample, the decompressed SHA-256 hashes, and the precise benchmark boundaries. The public archives span full sessions. These runs used prefixes, from session start through the last complete frame recovered from each download. Both replays reached a clean frame-boundary EOF with `session_complete: false`. The sample checksum requests returned HTTP 404. [Nasdaq sample directory](https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/)

| Workload | Nasdaq session | Feed frames | AAPL mutations | Other-symbol mutations | Skipped records | Errors |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Tuning | 2019-12-30 | 20,662,849 | 134,888 | 19,127,245 | 1,391,807 | 0 |
| Held-out | 2019-07-30 | 21,063,459 | 66,852 | 19,607,413 | 1,380,342 | 0 |

The reference validation recomputed price-level quantities and best prices from live orders every 10,000 AAPL mutations and at the final state. A separate Python reader and order dictionary agreed on feed and mutation counts, AAPL mutation mix, peak and final live order counts, and the top ten levels on both sides of each prefix. An exchange snapshot was unavailable.

At the tuning prefix's final checkpoint, the best bid was $287.3000 for 398 shares and the best ask was $287.3600 for 300 shares. The final order digests were `c80a21e104d7b955` and `dfdc7149feaf2610` for tuning and held-out, respectively.

## Book-update measurements

Five trials per session measured 50,000 predecoded AAPL mutations after applying the first 10,000 as warm-up. The benchmark seeds a fresh book for each timing pass. Replay throughput includes reading, decoding, routing and applying the entire decompressed prefix with a warm file cache.

| Session | Median updates/s | Median update p99 | Median replay frames/s |
| --- | ---: | ---: | ---: |
| December | 5.60M | 700 ns | 7.98M |
| July | 5.42M | 700 ns | 11.26M |

These historical reference measurements used one logical CPU on an Intel Core i7-1355U, Windows 11 and MinGW GCC 14.2.0 with `-O3 -DNDEBUG`. Clock resolution was 100 ns. Experiments caching price-level iterators and reusing order nodes on replacement gave inconsistent gains. The project retains the reference book. See [parallel replay](parallel-replay.md) for repeat measurements and the multi-symbol comparison.

## Prepare sample data

Run these PowerShell commands from the repository root after the [Release build](../README.md#build-and-test). Each download covers the first 256 MiB of a gzip archive. Prefix mode discards the incomplete final record. Compare the resulting hashes with the [manifest](captures.json).

```powershell
New-Item -ItemType Directory -Force out | Out-Null
curl.exe --fail --location --range 0-268435455 --max-filesize 268435456 `
  --output out/12302019.prefix.gz `
  'https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/12302019.NASDAQ_ITCH50.gz'
curl.exe --fail --location --range 0-268435455 --max-filesize 268435456 `
  --output out/07302019.prefix.gz `
  'https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/07302019.NASDAQ_ITCH50.gz'
python tools/prepare_capture.py out/12302019.prefix.gz out/12302019.itch --prefix
python tools/prepare_capture.py out/07302019.prefix.gz out/07302019.itch --prefix

$exe = 'build/release/itch_replay.exe'
Get-FileHash out/*.itch -Algorithm SHA256
```

## Validate and benchmark

Use fresh output paths for each run.

```powershell
foreach ($date in '12302019','07302019') {
    & $exe --file "out/$date.itch" --symbol AAPL --validate --checkpoint 10000
    python tools/run_trials.py $exe "out/$date.itch" "out/$date.jsonl" --symbol AAPL --begin 10000 --count 50000 --pairs 5 --reference-only
}
```
