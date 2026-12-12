# SPSC Queue

Header-only, lock-free, bounded single-producer / single-consumer queue for C++17.

```cpp
#include "spsc/spsc_queue.hpp"

spsc::Queue<int> q(1024);  // capacity is rounded up to a power of two

// producer thread
while (!q.try_push(42)) { /* full */ }

// consumer thread
int v;
while (!q.try_pop(v)) { /* empty */ }
```

`try_push`, `try_emplace` and `try_pop` never block. Exactly one thread may push and exactly one may pop.
`T` can be move-only and does not need a default constructor.

## Design

- **Ring buffer with ever-growing indices**: the slot is `index & mask`, so no slot is wasted to tell full from empty.
- **Acquire/release ordering**: no `seq_cst` stores, which compile to `xchg` on x86.
- **Cache-line separation**: the consumer's index, the producer's index and the read-only members each get their own line.
- **Cached indices**: each side re-reads the other side's index only when the queue looks full or empty.

## Benchmarks

Intel Core Ultra 7 258V (Lunar Lake: 4 P-cores, 4 E-cores), GCC 16, `-O3 -march=native`, `uint64_t` items,
capacity 65536, threads pinned. P = cpu0/cpu1, E = cpu4/cpu5.

**Round-trip latency** (ns, lower is better)

| | P ↔ P | E ↔ E | P ↔ E |
|---|---:|---:|---:|
| **spsc::Queue** | **267** | **135** | **465** |
| Boost.Lockfree `spsc_queue` 1.92 | 281 | 185 | 621 |
| `std::mutex` ring buffer | 1535 | 848 | 3216 |

**Throughput** (million items/s, higher is better)

| | P → P | E → E | P → E |
|---|---:|---:|---:|
| **spsc::Queue** | **288** | **242** | 37 |
| Boost.Lockfree `spsc_queue` 1.92 | 139 | 106 | **43** |
| `std::mutex` ring buffer | 3.3 | 6.6 | 3.8 |

**Single thread, uncontended push + pop** (ns, lower is better)

| spsc::Queue | Boost | mutex |
|---:|---:|---:|
| 2.37 | **2.01** | 41.8 |

Each value is the median of three full runs (mutex: one run), where a run is the median of 9 repetitions. One
further run was discarded because the CPU was throttled. `spsc::Queue` throughput varies a lot between runs
(P → P: 191 to 728, E → E: 134 to 278), so treat those two numbers as rough. Latency is much more stable.

## Build

Dependencies for tests and benchmarks (GoogleTest, Google Benchmark, Boost headers) come from conda. The presets
expect the environment at `~/miniconda3/envs/spsc`.

```bash
conda env create -f environment.yml

cmake --preset default && cmake --build --preset default -j8
ctest --preset default
./build/bench --benchmark_repetitions=9 --benchmark_report_aggregates_only=true

# ThreadSanitizer
cmake --preset tsan && cmake --build --preset tsan -j8 && ctest --preset tsan
```

To use the queue in another project, add `include/` to the include path.
