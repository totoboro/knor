#include "process.hpp"

#include <boost/property_tree/json_parser.hpp>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sstream>
#include <stdexcept>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

namespace bench {
namespace {

using Clock = std::chrono::steady_clock;

struct Pipe {
    int read = -1, write = -1;
    Pipe()
    {
        int fds[2];
        if (pipe(fds) < 0) throw std::runtime_error("cannot create worker pipe");
        read = fds[0];
        write = fds[1];
        fcntl(read, F_SETFL, O_NONBLOCK);
    }
    ~Pipe() { close_read(); close_write(); }
    void close_read() { if (read >= 0) close(read); read = -1; }
    void close_write() { if (write >= 0) close(write); write = -1; }

    void drain(std::string& out)
    {
        char buffer[8192];
        for (int i = 0; i < 16 && read >= 0; ++i) {
            const auto n = ::read(read, buffer, sizeof(buffer));
            if (n == 0) close_read();
            if (n <= 0) break;
            out.append(buffer, n);
            constexpr size_t limit = 256 * 1024;
            if (out.size() > limit) out.erase(0, out.size() - limit);
        }
    }
};

void receive(const std::string& line, Phase& phase, bool& finished, ProcessResult& r)
{
    boost::property_tree::ptree json;
    std::istringstream input(line);
    boost::property_tree::read_json(input, json);
    if (auto next = json.get_optional<std::string>("phase")) {
        if (finished) throw std::runtime_error("phase after verdict");
        if (*next == "setup" && phase == Phase::Load) phase = Phase::Setup;
        else if (*next == "solve" && phase == Phase::Setup) phase = Phase::Solve;
        else if (*next == "verification" && phase == Phase::Solve) phase = Phase::Verify;
        else throw std::runtime_error("unexpected worker phase");
        r.trial.parse = json.get("parse", r.trial.parse);
        r.trial.setup = json.get("construct", r.trial.setup);
        r.bisim = json.get("bisim", r.bisim);
        r.trial.solve = json.get("solve", r.trial.solve);
        r.trial.solve_start_rss = json.get("start_rss", r.trial.solve_start_rss);
        r.trial.solve_end_rss = json.get("end_rss", r.trial.solve_end_rss);
        return;
    }
    if (finished || phase != Phase::Verify) throw std::runtime_error("unexpected worker verdict");
    r.verdict = json.get<int>("verdict");
    r.trial.parse = json.get<double>("parse");
    r.trial.setup = json.get<double>("construct");
    r.bisim = json.get<double>("bisim");
    r.trial.solve = json.get<double>("solve");
    r.total = json.get<double>("total");
    r.trial.solve_start_rss = json.get<uint64_t>("start_rss");
    r.trial.solve_end_rss = json.get<uint64_t>("end_rss");
    r.trial.peak_rss = json.get<uint64_t>("peak_rss");
    if (!std::isfinite(r.trial.solve) || r.trial.solve < 0 || !std::isfinite(r.total) || r.total < 0)
        throw std::runtime_error("invalid worker timing");
    finished = true;
}

}

ProcessResult run_process(const std::vector<std::string>& args, const Options& o,
                          const volatile std::sig_atomic_t& quit, bool worker)
{
    Pipe output, errors, protocol;
    std::vector<char*> argv;
    for (const auto& arg : args) argv.push_back(const_cast<char*>(arg.c_str()));
    argv.push_back(nullptr);
    const auto start = Clock::now();
    const pid_t pid = fork();
    if (pid < 0) throw std::runtime_error("cannot fork Knor");
    if (pid == 0) {
        if (dup2(output.write, STDOUT_FILENO) < 0 || dup2(errors.write, STDERR_FILENO) < 0 ||
            dup2(protocol.write, 3) < 0) _exit(126);
        if (setpgid(0, 0) < 0 && getpgrp() != getpid()) _exit(126);
        for (int fd : {output.read, output.write, errors.read, errors.write, protocol.read, protocol.write})
            if (fd > 3) close(fd);
        execv(argv[0], argv.data());
        _exit(127);
    }
    setpgid(pid, pid);
    output.close_write();
    errors.close_write();
    protocol.close_write();

    ProcessResult r;
    Phase phase = Phase::Load;
    auto phase_start = start;
    std::string pending;
    bool finished = false;
    int status = 0;
    rusage usage{};
    r.trial.status = Status::Ok;

    auto drain = [&] {
        output.drain(r.output);
        errors.drain(r.errors);
        protocol.drain(pending);
        size_t newline;
        while ((newline = pending.find('\n')) != std::string::npos) {
            const auto line = pending.substr(0, newline);
            pending.erase(0, newline + 1);
            const auto previous = phase;
            r.protocol += line + '\n';
            if (r.protocol.size() > 16384) throw std::runtime_error("excess worker telemetry");
            receive(line, phase, finished, r);
            if (phase != previous) phase_start = Clock::now();
        }
    };

    bool reaped = false;
    try {
        while (true) {
            drain();
            const pid_t observed = wait4(pid, &status, WNOHANG, &usage);
            if (observed == pid) {
                reaped = true;
                drain();
                break;
            }
            if (observed < 0 && errno != EINTR)
                throw std::runtime_error(std::string("cannot wait for Knor: ") + std::strerror(errno));
            const double limit = phase == Phase::Solve ? o.timeout : o.safety_timeout;
            const double seconds = std::chrono::duration<double>(Clock::now() - phase_start).count();
            if (quit || (limit > 0 && seconds >= limit)) {
                r.trial.status = quit ? Status::Interrupted :
                    (phase == Phase::Solve ? Status::Timeout : Status::SafetyTimeout);
                break;
            }
            pollfd fds[] = {{output.read, POLLIN, 0}, {errors.read, POLLIN, 0}, {protocol.read, POLLIN, 0}};
            poll(fds, 3, 10);
        }
    } catch (const std::exception& error) {
        r.trial.status = Status::SolverError;
        r.trial.message = error.what();
    }
    if (!reaped) {
        kill(-pid, SIGKILL);
        kill(pid, SIGKILL);
        while (wait4(pid, &status, 0, &usage) < 0 && errno == EINTR) {}
        output.drain(r.output);
        errors.drain(r.errors);
    }
    r.elapsed = std::chrono::duration<double>(Clock::now() - start).count();
    if (WIFEXITED(status)) r.exit_code = WEXITSTATUS(status);
    if (WIFSIGNALED(status)) r.signal = WTERMSIG(status);
#if defined(__APPLE__)
    r.trial.peak_rss = std::max<uint64_t>(r.trial.peak_rss, usage.ru_maxrss);
#elif defined(__linux__)
    r.trial.peak_rss = std::max<uint64_t>(r.trial.peak_rss, uint64_t(usage.ru_maxrss) * 1024);
#endif
    if (r.trial.status == Status::Ok) {
        if (r.signal) r.trial.status = Status::Crash;
        else if (worker) {
            if (r.exit_code != 10 && r.exit_code != 20)
                r.trial.status = phase == Phase::Load || phase == Phase::Setup ? Status::SetupError : Status::SolverError;
            else if (!finished || !pending.empty() || r.verdict != r.exit_code ||
                     r.output != (r.verdict == 10 ? "REALIZABLE\n" : "UNREALIZABLE\n"))
                r.trial.status = Status::InvalidSolution;
            else if (o.timeout > 0 && r.trial.solve > o.timeout) {
                r.trial.status = Status::Timeout;
                phase = Phase::Solve;
            }
        } else if (r.exit_code != 0) r.trial.status = Status::SetupError;
    }
    if (r.trial.status != Status::Ok) r.trial.failure_phase = phase;
    return r;
}

}
