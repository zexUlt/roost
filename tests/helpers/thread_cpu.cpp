#include "helpers/thread_cpu.hpp"

#if defined(__APPLE__) || defined(__linux__)
#include <ctime>
#endif

namespace roost::testing {

std::int64_t ThreadCpuNs() {
#if defined(__APPLE__) || defined(__linux__)
    timespec now{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now) != 0) {
        return -1;
    }
    return static_cast<std::int64_t>(now.tv_sec) * 1'000'000'000 + now.tv_nsec;
#else
    return -1;
#endif
}

}  // namespace roost::testing
