#ifndef KNOR_BENCH_TELEMETRY_HPP
#define KNOR_BENCH_TELEMETRY_HPP

#include <chrono>
#include <cstdio>
#include <cstdint>
#include <sys/resource.h>
#include <unistd.h>

namespace bench {

inline std::uint64_t peak_rss()
{
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) != 0 || usage.ru_maxrss <= 0) return 0;
#if defined(__linux__)
    return static_cast<std::uint64_t>(usage.ru_maxrss) * 1024;
#elif defined(__APPLE__)
    return usage.ru_maxrss;
#else
    return 0;
#endif
}

// Dedicated descriptor, inherited only by a benchmark child. stdout still
// carries Knor's normal verdict and stderr remains available for diagnostics.
struct Telemetry {
    int fd = -1;
    double parse = -1;
    double construct = -1;
    double bisim = -1;
    double solve = -1;
    std::uint64_t start_rss = 0;
    std::uint64_t end_rss = 0;

    void phase(const char* name) const
    {
        if (fd >= 0)
            dprintf(fd, "{\"phase\":\"%s\",\"parse\":%.17g,\"construct\":%.17g,\"bisim\":%.17g,"
                    "\"solve\":%.17g,\"start_rss\":%llu,\"end_rss\":%llu}\n", name, parse, construct, bisim, solve,
                    static_cast<unsigned long long>(start_rss), static_cast<unsigned long long>(end_rss));
    }

    void result(int verdict) const
    {
        if (fd >= 0) {
            dprintf(fd, "{\"verdict\":%d,\"parse\":%.17g,\"construct\":%.17g,"
                    "\"bisim\":%.17g,\"solve\":%.17g,\"start_rss\":%llu,\"end_rss\":%llu,"
                    "\"peak_rss\":%llu,\"total\":%.17g}\n",
                    verdict, parse, construct, bisim, solve,
                    static_cast<unsigned long long>(start_rss),
                    static_cast<unsigned long long>(end_rss),
                    static_cast<unsigned long long>(peak_rss()),
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
        }
    }

private:
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
};

}
#endif
