/*
 * Copyright 2026 Tom van Dijk
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "bench.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <limits>
#include <numeric>
#include <sstream>
#include <stdexcept>
#include <system_error>


namespace bench {

const char*
status_name(Status status)
{
    switch (status) {
        case Status::Ok: return "ok";
        case Status::SolverError: return "solver_error";
        case Status::InvalidSolution: return "invalid_solution";
        case Status::SetupError: return "setup_error";
        case Status::Timeout: return "timeout";
        case Status::SafetyTimeout: return "safety_timeout";
        case Status::MemoryFailure: return "memory_failure";
        case Status::Crash: return "crash";
        case Status::Interrupted: return "interrupted";
    }
    return "unknown";
}

const char*
phase_name(Phase phase)
{
    switch (phase) {
        case Phase::None: return "";
        case Phase::Setup: return "setup";
        case Phase::Solve: return "solve";
        case Phase::Verify: return "verification";
        case Phase::Load: return "load";
    }
    return "";
}

std::string
failure_label(Status status, Phase phase)
{
    std::string label = status_name(status);
    if (phase != Phase::None) label += std::string(" (") + phase_name(phase) + ')';
    return label;
}

void
record_failure(Trial& trial, Phase phase, const std::exception& error)
{
    trial.failure_phase = phase;
    trial.status = phase == Phase::Solve ? Status::SolverError :
                   phase == Phase::Verify ? Status::InvalidSolution : Status::SetupError;
    const auto* system = dynamic_cast<const std::system_error*>(&error);
    if (dynamic_cast<const std::bad_alloc*>(&error) ||
        (system && system->code() == std::errc::not_enough_memory)) {
        trial.status = Status::MemoryFailure;
    }
    trial.message = error.what();
}

Stats
summarize(std::vector<double> values)
{
    Stats result;
    result.samples = values.size();
    if (values.empty()) return result;
    result.mean = std::accumulate(values.begin(), values.end(), 0.0) / (double)values.size();
    std::sort(values.begin(), values.end());
    auto quantile = [&](double p) {
        const double position = p * (double)(values.size() - 1);
        const size_t i = (size_t)position;
        const size_t j = std::min(i + 1, values.size() - 1);
        return values[i] + (values[j] - values[i]) * (position - (double)i);
    };
    result.median = quantile(0.5);
    result.q1 = quantile(0.25);
    result.q3 = quantile(0.75);
    for (double& v : values) v = std::abs(v - result.median);
    std::sort(values.begin(), values.end());
    result.mad = quantile(0.5);
    return result;
}

void
Cell::add_sample(double seconds)
{
    values.push_back(seconds);
    solve_total += seconds;
}

void
Cell::extend_sampling(const Options& o)
{
    if (complete(o.repeats) && solve_total < o.min_solve_time && (int)values.size() < o.max_repeats) {
        required = (int)values.size() + 1;
    }
}

const Stats&
Cell::stats() const
{
    if (cache.samples != values.size()) cache = summarize(values);
    return cache;
}

std::optional<double>
Cell::par2(const Options& o) const
{
    if (failure && failure != Status::Timeout) return std::nullopt;
    const int timeouts = solve_timeouts + skipped_timeouts;
    const int rounds = target(o.repeats);
    if (values.size() + (size_t)timeouts != (size_t)rounds) return std::nullopt;
    return solve_total / rounds + 2 * ((double)timeouts / rounds) * o.timeout;
}

std::string
Case::status(size_t s, int repeats) const
{
    if (fully_preprocessed) return "preprocessed";
    const Cell& cell = cells[s];
    if (cell.failure && *cell.failure != Status::SetupError) return status_name(*cell.failure);
    if (input_failed) return "input_error";
    if (prep_failed) return "preparation_error";
    if (cell.failure) return status_name(*cell.failure);
    return cell.complete(repeats) ? "ok" : "incomplete";
}

std::string
duration(double seconds)
{
    std::ostringstream out;
    out << std::fixed;
    if (seconds < 0.001) {
        out << std::setprecision(seconds < 0.00001 ? 2 : 1) << seconds * 1e6 << " us";
    } else if (seconds < 1) {
        out << std::setprecision(seconds < 0.01 ? 2 : 1) << seconds * 1e3 << " ms";
    } else {
        out << std::setprecision(2) << seconds << " s";
    }
    return out.str();
}

std::string
seconds_setting(double seconds)
{
    if (seconds <= 0) return "off";
    std::ostringstream out;
    if (seconds < 1) {
        out << seconds * 1e3 << " ms";
    } else {
        out << seconds << " s";
    }
    return out.str();
}

std::vector<int>
heatmap_colors(const std::vector<double>& values)
{
    // green, yellow-green, yellow, orange, red
    static const int palette[] = {82, 118, 154, 190, 226, 220, 214, 208, 202, 196};
    std::vector<int> colors(values.size(), -1);
    std::vector<size_t> order;
    for (size_t i = 0; i < values.size(); i++) {
        if (std::isfinite(values[i]) && values[i] >= 0) order.push_back(i);
    }
    if (order.empty()) return colors;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return values[a] < values[b]; });
    if (values[order.front()] == values[order.back()]) {
        for (size_t i : order) colors[i] = 226;
        return colors;
    }
    for (size_t first = 0; first < order.size();) {
        // a run of equal values shares the rank of its middle
        size_t last = first + 1;
        while (last < order.size() && values[order[last]] == values[order[first]]) last++;
        double rank = ((double)first + (double)(last - 1)) / 2 / (double)(order.size() - 1);
        if (first == 0) rank = 0;
        else if (last == order.size()) rank = 1;
        const double scaled = std::max(0.0, std::min(1.0, (rank - 0.05) / 0.90));
        const int color = palette[(size_t)std::round(scaled * 9)];
        for (size_t i = first; i < last; i++) colors[order[i]] = color;
        first = last;
    }
    return colors;
}

namespace {

const uint64_t FNV_OFFSET = 14695981039346656037ULL;
const uint64_t FNV_PRIME = 1099511628211ULL;

struct Fnv
{
    uint64_t h = FNV_OFFSET;

    void byte(unsigned char c)
    {
        h ^= c;
        h *= FNV_PRIME;
    }

    void word(uint64_t x)
    {
        for (int i = 0; i < 8; i++) {
            byte((unsigned char)(x & 255));
            x >>= 8;
        }
    }
};

}

std::optional<uint64_t>
file_fingerprint(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    Fnv fnv;
    char data[65536];
    while (in) {
        in.read(data, sizeof(data));
        for (std::streamsize i = 0; i < in.gcount(); i++) fnv.byte((unsigned char)data[i]);
    }
    if (in.bad()) return std::nullopt;
    return fnv.h;
}

std::string
hex64(uint64_t value)
{
    std::ostringstream out;
    out << std::hex << std::setw(16) << std::setfill('0') << value;
    return out.str();
}

uint64_t
mix(uint64_t x)
{
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

uint64_t
round_seed(uint64_t schedule_seed, uint64_t game, int round)
{
    return mix(schedule_seed ^ game ^ ((uint64_t)round + 0xd1b54a32d192ed03ULL));
}

}
