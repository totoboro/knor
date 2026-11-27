#include "bench/bench.hpp"

#include <cmath>
#include <iostream>

int main()
{
    const auto stats = bench::summarize({100, 2, 3, 1});
    if (stats.samples != 4 || stats.mean != 26.5 || stats.median != 2.5 ||
        stats.q1 != 1.75 || stats.q3 != 27.25 || stats.mad != 1) {
        std::cerr << "incorrect solve statistics\n";
        return 1;
    }

    bench::Options settings;
    settings.repeats = 2;
    settings.max_repeats = 3;
    settings.min_solve_time = .01;
    bench::Cell cell;
    for (int i = 0; i < 3; ++i) {
        cell.add_sample(.001);
        cell.extend_sampling(settings);
        if (cell.complete(settings.repeats) != (i == 2)) {
            std::cerr << "unexpected adaptive completion\n";
            return 1;
        }
    }
    if (!cell.capped(settings) || std::abs(cell.accumulated_solve() - .003) > 1e-12) {
        std::cerr << "adaptive cap or accumulated time is incorrect\n";
        return 1;
    }
    return 0;
}
