#ifndef KNOR_BENCH_PROCESS_HPP
#define KNOR_BENCH_PROCESS_HPP

#include "bench.hpp"

namespace bench {

struct ProcessResult {
    Trial trial;
    int exit_code = -1;
    int signal = 0;
    int verdict = 0;
    double elapsed = -1;
    double total = -1;
    double bisim = -1;
    std::string output, errors, protocol;
};

ProcessResult run_process(const std::vector<std::string>& args, const Options& options,
                          const volatile std::sig_atomic_t& quit, bool worker);

}
#endif
