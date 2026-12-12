# Parallel Nasdaq replay

One book worker gave the highest median paired throughput on both workloads. Four workers missed the 1.5× hypothesis, reaching 0.870× inline on development and 0.905× on validation. Inline had the lowest dispatch-to-apply latency.

### What limited scaling

The initial per-event mutex and condition-variable queues delivered 0.553× inline throughput with one worker and 0.373× with four. The dispatcher never waited for capacity with four workers in the profile, and the busiest queue peaked at 306 of 1,024 entries. This pointed to handoff and scheduling overhead. The single optimization round amortized synchronization by publishing up to 32 events at once per shard. The consumer keeps each range reserved through application.

Four-worker median development throughput rose from 2.176M to 4.106M frames/sec across the two runs. Profile p99 rose from 78 to 243 µs. The trials varied substantially, including a slowdown in the last two batched development trials. The paired ratios account for each trial's inline speed. Queue peaks count published events, including in-flight batches in the batched implementation. Unpublished staging occupies the same bounded storage. Sparse shards can wait until a barrier or final drain.

In validation, one worker beat inline in four of five pairs, with a median paired gain of 16.3%. Its p99 rose from 0.7 to 378.8 µs and median peak RSS rose from 5.43 to 5.54 MiB. Four workers used 5.84 MiB and had a 350 µs p99. The busiest shard handled 291,918 updates versus 169,181 on the lightest. Four-worker profiles showed zero full-queue wait on both inputs. The single reader still handles file framing, decode and dispatch for every frame, while extra workers add scheduling and synchronization costs. The measurements support a handoff bottleneck but cannot isolate time spent in each scheduler or cache operation.

## Held-out throughput calculation

Match timed July runs by trial ID. Each run processed 2,000,000 frames and 841,580 selected mutations. The table rounds rates to whole frames per second.

| Trial | Inline frames/s | One worker frames/s | Gain |
|---:|---:|---:|---:|
| 1 | 5,410,927 | 6,056,070 | +11.92% |
| 2 | 4,916,102 | 6,096,453 | +24.01% |
| 3 | 5,599,038 | 6,899,376 | +23.22% |
| 4 | 5,562,592 | 6,470,576 | +16.32% |
| 5 | 6,008,090 | 5,817,082 | -3.18% |

The median of `100 * (worker / inline - 1)` across pairs is 16.32% (trial 4). Dividing the independent medians gives 9.60% because the worker median comes from trial 2 and the inline median from trial 4. Five pairs on one machine give limited evidence about other workloads.

## Workloads and method

All paired comparisons use the inline path in the same executable as the worker variants.

Both inputs start at byte zero with empty books. From the [Nasdaq prefixes](captures.json), take frames 1 through 2,000,000 inclusive. Development uses December 30, 2019 (bytes [0, 58,308,632), 1,034,738 mutations). Validation uses July 30, 2019 (bytes [0, 58,644,310), 841,580 mutations). Select the 32 most active symbols by December mutation count, in descending order, with directory entries in both captures. July performance was reserved for validation. The symbol list stays fixed. Each session resolves its own stock locates.

The dispatcher assigns list index modulo worker count. Zero workers runs inline on one thread. One, two and four workers use two, three and five threads respectively, including the reader. Each owned book applies events in feed order even when timestamps tie. At each 500,000-frame barrier the dispatcher stops, drains all shards, and checks symbol totals. The runner compares full depth, best quotes and sorted-order digests with inline results at each barrier and EOF or frame limit. The final checkpoint coincides with the frame limit. An independent Python reader also rebuilt each book at the same four offsets per session.

Windows 11 build 26300, Intel Core i7-1355U (10 cores, 12 logical CPUs), MinGW GCC 14.2.0, CMake 4.5.1, Ninja, C++20 Release with `-O3 -DNDEBUG`. Multi-symbol processes inherited CPUs 0–11. Process CPU seconds divided by elapsed seconds estimates occupied cores. Individual runs start fresh and execute sequentially. A sequential SHA-256 read warms the file cache. Throughput includes open, read, decode, route, enqueue, apply and final drain. Thread creation, decompression, per-event timers, comparisons and result formatting are excluded.

Each group starts with validation and one instrumented run per variant, then five throughput trials alternating 0/1/2/4 and 4/2/1/0. Rates and peak working set are medians. Speedup is the median of each trial's frames/sec divided by its inline rate. Individual rates are in millions of frames/sec. Latency uses all selected mutations from the separate profile, starting just before routing and ending immediately after application. It includes enqueue waits. Decode time measures payload decoding alone. Apply time sums across workers and can overlap decoding. Wait measures dispatcher blocking for capacity. Timer overhead and scheduling affect the profile.

### Historical AAPL reproduction

The original single-symbol runner pinned to CPU 0. Five repetitions used each full decompressed prefix for replay, and selected AAPL mutations [10,000, 60,000) for predecoded book timing. The two inputs totaled 41,726,308 frames and 201,740 AAPL mutations. Historical comparison values come from the [first experiment](experiment.md).

| Session | M frames/s prior / rerun | M updates/s prior / rerun | Book p99 ns prior / rerun |
|---|---:|---:|---:|
| December | 7.98 / 7.29 | 5.60 / 4.60 | 700 / 700 |
| July | 11.26 / 12.86 | 5.42 / 6.29 | 700 / 600 |

The original peak replay rate and 5.60M update rate came from different sessions. Clock readings in the original book benchmark were quantized in 100 ns steps.

### Correctness checks

The fixture suite covers interleaved equal timestamps, capacity-one backpressure, repeated runs, boundary EOF, terminator, partial input, worker errors and drain with outstanding work. MinGW failed to link a ThreadSanitizer probe with `cannot find -ltsan`. Debug checks use libstdc++ iterator validation. The independent reconstruction and release trial logs live outside Git.

## Paired trials

### December with per-event queues

| Book workers | M frames/s | M applied/s | Paired speedup | p50 / p95 / p99 (µs) | RSS (MiB) | CPU cores |
|---:|---:|---:|---:|---:|---:|---:|
| 0 | 5.759 | 2.980 | 1.000× | 0.2 / 0.4 / 0.6 | 5.43 | 0.96 |
| 1 | 3.184 | 1.647 | 0.553× | 109.4 / 428.8 / 628.3 | 5.55 | 1.59 |
| 2 | 2.453 | 1.269 | 0.426× | 12.0 / 46.9 / 139.7 | 5.65 | 2.03 |
| 4 | 2.176 | 1.126 | 0.373× | 13.5 / 35.6 / 78.0 | 5.84 | 2.34 |

| Workers | Trial 1 | Trial 2 | Trial 3 | Trial 4 | Trial 5 | Paired speedup range |
|---:|---:|---:|---:|---:|---:|---:|
| 0 | 4.546 | 5.756 | 6.088 | 5.759 | 6.002 | 1.000–1.000 |
| 1 | 2.835 | 2.990 | 3.184 | 3.184 | 3.725 | 0.519–0.624 |
| 2 | 2.663 | 2.453 | 1.966 | 2.399 | 2.768 | 0.323–0.586 |
| 4 | 2.060 | 2.144 | 2.266 | 2.176 | 2.224 | 0.371–0.453 |

| Workers | Applied by shard | Queue peaks | Profile ms | Decode ms | Apply ms | Full wait ms |
|---:|---|---|---:|---:|---:|---:|
| 0 | 1034738 | 0 | 698.8 | 111.2 | 166.4 | 0.0 |
| 1 | 1034738 | 1024 | 705.9 | 107.0 | 222.5 | 4.8 |
| 2 | 544819 / 489919 | 1024 / 647 | 1026.9 | 125.2 | 404.8 | 0.9 |
| 4 | 288514 / 262637 / 256305 / 227282 | 247 / 306 / 169 / 265 | 1313.9 | 142.1 | 586.7 | 0.0 |

### December with batched queues

| Book workers | M frames/s | M applied/s | Paired speedup | p50 / p95 / p99 (µs) | RSS (MiB) | CPU cores |
|---:|---:|---:|---:|---:|---:|---:|
| 0 | 5.388 | 2.787 | 1.000× | 0.2 / 0.4 / 0.6 | 5.43 | 0.94 |
| 1 | 5.381 | 2.784 | 1.054× | 19.6 / 169.7 / 592.4 | 5.56 | 1.68 |
| 2 | 4.665 | 2.414 | 0.985× | 31.3 / 83.6 / 181.1 | 5.66 | 2.17 |
| 4 | 4.106 | 2.124 | 0.870× | 42.7 / 138.0 / 243.0 | 5.84 | 2.07 |

| Workers | Trial 1 | Trial 2 | Trial 3 | Trial 4 | Trial 5 | Paired speedup range |
|---:|---:|---:|---:|---:|---:|---:|
| 0 | 5.772 | 5.388 | 5.493 | 3.061 | 2.521 | 1.000–1.000 |
| 1 | 5.381 | 5.536 | 5.787 | 4.713 | 3.774 | 0.932–1.540 |
| 2 | 5.231 | 5.309 | 4.270 | 4.665 | 3.409 | 0.777–1.524 |
| 4 | 4.618 | 4.689 | 3.495 | 4.106 | 3.479 | 0.636–1.380 |

| Workers | Applied by shard | Queue peaks | Profile ms | Decode ms | Apply ms | Full wait ms |
|---:|---|---|---:|---:|---:|---:|
| 0 | 1034738 | 0 | 701.5 | 110.3 | 166.8 | 0.0 |
| 1 | 1034738 | 1024 | 546.2 | 101.7 | 203.3 | 5.0 |
| 2 | 544819 / 489919 | 1024 / 832 | 628.8 | 116.0 | 302.2 | 0.7 |
| 4 | 288514 / 262637 / 256305 / 227282 | 384 / 416 / 352 / 288 | 660.9 | 116.4 | 298.0 | 0.0 |

### July with batched queues

| Book workers | M frames/s | M applied/s | Paired speedup | p50 / p95 / p99 (µs) | RSS (MiB) | CPU cores |
|---:|---:|---:|---:|---:|---:|---:|
| 0 | 5.563 | 2.341 | 1.000× | 0.2 / 0.4 / 0.7 | 5.43 | 0.97 |
| 1 | 6.096 | 2.565 | 1.163× | 26.3 / 149.6 / 378.8 | 5.54 | 1.67 |
| 2 | 5.036 | 2.119 | 0.949× | 41.1 / 112.0 / 213.6 | 5.65 | 1.96 |
| 4 | 4.879 | 2.053 | 0.905× | 52.7 / 191.0 / 350.0 | 5.84 | 2.20 |

| Workers | Trial 1 | Trial 2 | Trial 3 | Trial 4 | Trial 5 | Paired speedup range |
|---:|---:|---:|---:|---:|---:|---:|
| 0 | 5.411 | 4.916 | 5.599 | 5.563 | 6.008 | 1.000–1.000 |
| 1 | 6.056 | 6.096 | 6.899 | 6.471 | 5.817 | 0.968–1.240 |
| 2 | 5.036 | 5.008 | 5.367 | 5.278 | 5.018 | 0.835–1.019 |
| 4 | 4.808 | 4.879 | 5.082 | 5.036 | 4.843 | 0.806–0.992 |

| Workers | Applied by shard | Queue peaks | Profile ms | Decode ms | Apply ms | Full wait ms |
|---:|---|---|---:|---:|---:|---:|
| 0 | 841580 | 0 | 720.2 | 118.9 | 151.9 | 0.0 |
| 1 | 841580 | 1024 | 643.9 | 127.3 | 224.6 | 2.3 |
| 2 | 380481 / 461099 | 416 / 1024 | 724.0 | 134.6 | 308.5 | 0.1 |
| 4 | 173798 / 291918 / 206683 / 169181 | 224 / 480 / 256 / 192 | 704.5 | 128.9 | 292.4 | 0.0 |

## Applied mutations in dispatch order

| Symbol | December | July |
|---|---:|---:|
| UN | 86,254 | 37,243 |
| SAP | 65,287 | 48,410 |
| RIO | 63,770 | 22,864 |
| BUD | 49,398 | 40,646 |
| PHG | 46,996 | 24,668 |
| MT | 44,119 | 76,065 |
| NVS | 43,512 | 22,476 |
| DEO | 38,467 | 26,058 |
| AZN | 37,535 | 23,932 |
| PUK | 37,102 | 17,149 |
| ARGX | 37,067 | 30,215 |
| ASML | 31,792 | 18,397 |
| FMS | 30,880 | 27,355 |
| SNY | 30,744 | 30,933 |
| BBL | 30,248 | 36,174 |
| EQNR | 27,342 | 19,590 |
| BMY | 23,990 | 798 |
| UL | 23,496 | 53,991 |
| GSK | 23,232 | 22,639 |
| HSBC | 22,821 | 25,670 |
| BP | 22,696 | 26,197 |
| NVO | 22,369 | 31,008 |
| WPP | 21,418 | 22,789 |
| BTI | 21,033 | 20,264 |
| CRH | 20,860 | 15,662 |
| AU | 20,740 | 10,114 |
| RDS.A | 19,911 | 31,155 |
| RELX | 19,374 | 7,840 |
| NGG | 19,303 | 17,943 |
| VOD | 18,780 | 24,248 |
| IHG | 17,147 | 18,371 |
| ING | 17,055 | 10,716 |

## Reproduction

[Build the Release executable](../README.md#build-and-test) and [prepare both captures](experiment.md#prepare-sample-data). Run from the repository root with Python 3.11+ and Git on PATH. Use fresh JSONL filenames. These commands measure the batched implementation. The per-event queues above were an earlier prototype.

```powershell
$exe = 'build/release/itch_replay.exe'
$dec = 'out/12302019.itch'
$jul = 'out/07302019.itch'
$symbols = 'UN,SAP,RIO,BUD,PHG,MT,NVS,DEO,AZN,PUK,ARGX,ASML,FMS,SNY,BBL,EQNR,BMY,UL,GSK,HSBC,BP,NVO,WPP,BTI,CRH,AU,RDS.A,RELX,NGG,VOD,IHG,ING'
& $exe --file $dec --symbols $symbols --workers 0 --max-frames 2000000
& $exe --file $dec --symbols $symbols --workers 4 --capacity 1024 --max-frames 2000000 --checkpoint 500000
& $exe --file $dec --symbols $symbols --workers 4 --capacity 1024 --max-frames 2000000 --profile
python tools/multi_trials.py $exe $dec out/smoke.jsonl --symbols $symbols --max-frames 500000 --pairs 1 --capacity 1024 --checkpoint 125000
python tools/multi_trials.py $exe $dec out/batch.jsonl --symbols $symbols --max-frames 2000000 --pairs 5 --capacity 1024 --checkpoint 500000
python tools/multi_trials.py $exe $jul out/validation.jsonl --symbols $symbols --max-frames 2000000 --pairs 5 --capacity 1024 --checkpoint 500000
```
