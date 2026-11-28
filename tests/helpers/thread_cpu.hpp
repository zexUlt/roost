#pragma once

#include <cstdint>

namespace roost::testing {

// CPU time (user + system) of the calling thread in ns, with the resolution of
// the clock itself (clock_gettime(CLOCK_THREAD_CPUTIME_ID), which has
// nanoseconds on macOS and Linux; thread_info on macOS counts microseconds, too
// coarse for a budget of 20 us). A thread that waits burns none. -1 where the
// platform has no such clock.
std::int64_t ThreadCpuNs();

}  // namespace roost::testing
