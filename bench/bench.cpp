// Benchmarks built on Google Benchmark. Every thread is pinned, since P-cores and E-cores
// give very different numbers.
//
// BM_Throughput  : one iteration = move `items` items producer -> consumer. The consumer thread
//                  lives for the whole benchmark, so thread creation is not measured.
// BM_PingPong    : one iteration = one round trip through two queues. The queues hold at most one
//                  item, so this measures latency in the nearly-empty case.
// BM_SingleThread: one thread, push+pop. Measures instruction cost alone, no coherence traffic.
//
// GB's ->Threads() runs the same body on every thread, which doesn't fit asymmetric
// producer/consumer roles, so the second thread is managed by hand.
//
// Examples:
//   ./build/bench --benchmark_repetitions=9 --benchmark_report_aggregates_only=true
//   ./build/bench --benchmark_filter='Throughput.*pcpu:0/ccpu:1'
#include "ref/boost_queue.hpp"
#include "ref/mutex_queue.hpp"
#include "spsc/spsc_queue.hpp"

#include <benchmark/benchmark.h>
#include <pthread.h>
#include <sched.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <thread>

namespace {

using U64 = std::uint64_t;

constexpr std::size_t kCapacity = 65536;
constexpr U64 kStop = std::numeric_limits<U64>::max();

bool pin_to_cpu(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    return pthread_setaffinity_np(pthread_self(), sizeof(set), &set) == 0;
}

// Restores the main thread's affinity once the benchmark finishes.
struct AffinityGuard {
    cpu_set_t saved;
    AffinityGuard() { pthread_getaffinity_np(pthread_self(), sizeof(saved), &saved); }
    ~AffinityGuard() { pthread_setaffinity_np(pthread_self(), sizeof(saved), &saved); }
};

template <typename Q>
void push_spin(Q& q, U64 v) {
    while (!q.try_push(v)) {
    }
}

template <typename Q>
U64 pop_spin(Q& q) {
    U64 v;
    while (!q.try_pop(v)) {
    }
    return v;
}

template <typename Q>
void BM_Throughput(benchmark::State& state) {
    const int cpu_p = static_cast<int>(state.range(0));
    const int cpu_c = static_cast<int>(state.range(1));
    const U64 items = static_cast<U64>(state.range(2));

    AffinityGuard guard;
    if (!pin_to_cpu(cpu_p)) {
        state.SkipWithError("failed to pin producer");
        return;
    }

    Q q(kCapacity);
    // Round handshake: the producer bumps `started`, the consumer answers through `finished`.
    alignas(64) std::atomic<U64> started{0};
    alignas(64) std::atomic<U64> finished{0};
    alignas(64) std::atomic<int> pinned{-1};
    U64 sum = 0;  // written by the consumer before it publishes `finished`

    std::thread consumer([&] {
        pinned.store(pin_to_cpu(cpu_c) ? 1 : 0, std::memory_order_release);
        for (U64 round = 1;; ++round) {
            U64 s;
            while ((s = started.load(std::memory_order_acquire)) < round) {
            }
            if (s == kStop) {
                return;
            }
            U64 local = 0;
            for (U64 i = 0; i < items; ++i) {
                local += pop_spin(q);
            }
            sum = local;
            finished.store(round, std::memory_order_release);
        }
    });
    while (pinned.load(std::memory_order_acquire) < 0) {
    }

    if (pinned.load(std::memory_order_relaxed) == 0) {
        state.SkipWithError("failed to pin consumer");
    }
    U64 round = 0;
    for (auto _ : state) {
        ++round;
        started.store(round, std::memory_order_release);
        for (U64 i = 0; i < items; ++i) {
            push_spin(q, i);
        }
        while (finished.load(std::memory_order_acquire) < round) {
        }
        if (sum != items * (items - 1) / 2) {
            state.SkipWithError("checksum mismatch");
            break;
        }
    }
    started.store(kStop, std::memory_order_release);
    consumer.join();
    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(items));
}

template <typename Q>
void BM_PingPong(benchmark::State& state) {
    const int cpu_a = static_cast<int>(state.range(0));
    const int cpu_b = static_cast<int>(state.range(1));

    AffinityGuard guard;
    if (!pin_to_cpu(cpu_a)) {
        state.SkipWithError("failed to pin ping thread");
        return;
    }

    Q ping(kCapacity);
    Q pong(kCapacity);
    std::thread echo([&] {
        push_spin(pong, pin_to_cpu(cpu_b) ? 1 : 0);
        for (U64 v; (v = pop_spin(ping)) != kStop;) {
            push_spin(pong, v);
        }
    });

    if (pop_spin(pong) == 0) {
        state.SkipWithError("failed to pin echo thread");
    }
    U64 i = 0;
    for (auto _ : state) {
        push_spin(ping, i);
        if (pop_spin(pong) != i) {
            state.SkipWithError("wrong echo");
            break;
        }
        ++i;
    }
    push_spin(ping, kStop);
    echo.join();
}

template <typename Q>
void BM_SingleThread(benchmark::State& state) {
    AffinityGuard guard;
    if (!pin_to_cpu(static_cast<int>(state.range(0)))) {
        state.SkipWithError("failed to pin");
        return;
    }
    // glibc mutexes are much cheaper until the process creates its first thread. Create one
    // here so the result does not depend on which benchmarks ran earlier.
    std::thread([] {}).join();

    Q q(kCapacity);
    U64 v = 0;
    for (auto _ : state) {
        q.try_push(v);
        q.try_pop(v);
        benchmark::DoNotOptimize(v);
    }
    state.SetItemsProcessed(state.iterations());
}

// cpu0-3: P-cores (private L2), cpu4-7: LP E-cores (shared L2)
template <int kItems>
void throughput_args(benchmark::Benchmark* b) {
    b->ArgNames({"pcpu", "ccpu", "items"});
    b->Args({0, 1, kItems})->Args({4, 5, kItems})->Args({0, 4, kItems});
    b->UseRealTime()->Unit(benchmark::kMillisecond);
}

void pingpong_args(benchmark::Benchmark* b) {
    b->ArgNames({"cpu", "cpu"})->Args({0, 1})->Args({4, 5})->Args({0, 4})->UseRealTime();
}

using Spsc = spsc::Queue<U64>;
using Boost = spsc::compare::BoostQueue<U64>;
using Mutex = spsc::compare::MutexQueue<U64>;

BENCHMARK_TEMPLATE(BM_Throughput, Spsc)->Apply(throughput_args<(1 << 25)>);
BENCHMARK_TEMPLATE(BM_Throughput, Boost)->Apply(throughput_args<(1 << 25)>);
BENCHMARK_TEMPLATE(BM_Throughput, Mutex)->Apply(throughput_args<(1 << 20)>);  // far slower

BENCHMARK_TEMPLATE(BM_PingPong, Spsc)->Apply(pingpong_args);
BENCHMARK_TEMPLATE(BM_PingPong, Boost)->Apply(pingpong_args);
BENCHMARK_TEMPLATE(BM_PingPong, Mutex)->Apply(pingpong_args);

BENCHMARK_TEMPLATE(BM_SingleThread, Spsc)->ArgName("cpu")->Arg(0);
BENCHMARK_TEMPLATE(BM_SingleThread, Boost)->ArgName("cpu")->Arg(0);
BENCHMARK_TEMPLATE(BM_SingleThread, Mutex)->ArgName("cpu")->Arg(0);

}  // namespace

BENCHMARK_MAIN();
