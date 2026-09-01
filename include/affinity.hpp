#pragma once

// Best-effort thread pinning. In a real low-latency pipeline you pin the feed
// handler and the matching engine to dedicated, isolated cores so the scheduler
// never migrates or deschedules them mid-hot-path -- which is exactly what blows
// out the p99.9 tail in the tick-to-trade benchmark.
//
// Linux exposes per-thread affinity via pthread_setaffinity_np; macOS has no
// supported equivalent, so pin_thread() is a no-op there and returns false. The
// benchmark reports which case it hit so the numbers are interpreted honestly.

namespace lob {

#if defined(__linux__)
#include <pthread.h>
#include <sched.h>

inline bool pin_thread(int core) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(core, &set);
    return pthread_setaffinity_np(pthread_self(), sizeof(set), &set) == 0;
}

inline const char* affinity_backend() { return "linux/pthread_setaffinity_np"; }

#else  // macOS and others: no supported per-thread pinning.

inline bool pin_thread(int /*core*/) { return false; }
inline const char* affinity_backend() { return "none (unsupported on this OS)"; }

#endif

}  // namespace lob
