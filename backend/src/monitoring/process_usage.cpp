#include "monitoring/process_usage.hpp"

#ifdef _WIN32
#include <windows.h>
// After windows.h, which it relies on.
#include <psapi.h>
#else
#include <fstream>

#include <sys/resource.h>
#include <unistd.h>
#endif

namespace cdn::monitoring {

#ifdef _WIN32

ProcessUsage processUsage() {
    ProcessUsage usage;
    FILETIME created{};
    FILETIME exited{};
    FILETIME kernel{};
    FILETIME user{};
    if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) {
        const auto seconds = [](const FILETIME& time) {  // Counts 100 ns.
            return static_cast<double>(std::uint64_t{time.dwHighDateTime} << 32 |
                                       time.dwLowDateTime) / 1e7;
        };
        usage.cpuSeconds = seconds(kernel) + seconds(user);
    }
    PROCESS_MEMORY_COUNTERS memory{};
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory))) {
        usage.memoryBytes = memory.WorkingSetSize;
    }
    return usage;
}

#else

ProcessUsage processUsage() {
    ProcessUsage usage;
    rusage times{};
    if (getrusage(RUSAGE_SELF, &times) == 0) {
        const auto seconds = [](const timeval& time) {
            return static_cast<double>(time.tv_sec) + static_cast<double>(time.tv_usec) / 1e6;
        };
        usage.cpuSeconds = seconds(times.ru_utime) + seconds(times.ru_stime);
    }
    std::uint64_t total = 0;
    std::uint64_t resident = 0;  // Both in pages.
    if (std::ifstream("/proc/self/statm") >> total >> resident) {
        usage.memoryBytes = resident * static_cast<std::uint64_t>(sysconf(_SC_PAGESIZE));
    }
    return usage;
}

#endif

}  // namespace cdn::monitoring
