#include "bench.hpp"
#include "cxxopts.hpp"
#include "json.hpp"
#include "live.hpp"
#include "process.hpp"
#include "summary.hpp"

#include <algorithm>
#include <boost/property_tree/json_parser.hpp>
#include <climits>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <numeric>
#include <random>
#include <set>
#include <string_view>
#include <sys/file.h>
#include <sys/utsname.h>
#include <unistd.h>
#include <fcntl.h>

namespace fs = std::filesystem;

namespace bench {
namespace {

volatile std::sig_atomic_t quit = 0;
using Tree = boost::property_tree::ptree;

Tree parse_json(const std::string& line)
{
    Tree tree;
    std::istringstream in(line);
    boost::property_tree::read_json(in, tree);
    return tree;
}

std::string identity(const fs::path& path)
{
    const auto hash = file_fingerprint(path.string());
    if (!hash) throw std::runtime_error("cannot fingerprint " + path.string());
    return hex64(*hash);
}

std::vector<SolverRun> discover(const Options& options)
{
    const auto r = run_process({options.knor, "--sym-solvers"}, options, quit, false);
    if (r.trial.status != Status::Ok) {
        throw std::runtime_error("cannot list symbolic solvers from " + options.knor + " (" +
            status_name(r.trial.status) + ", exit " + std::to_string(r.exit_code) +
            ", signal " + std::to_string(r.signal) + "): " + r.trial.message + r.errors);
    }
    std::vector<SolverRun> solvers;
    std::set<std::string> ids;
    std::istringstream input(r.output);
    for (std::string line; std::getline(input, line);) {
        const auto tab = line.find('\t');
        const auto id = line.substr(0, tab);
        if (tab == std::string::npos || id.empty() || id.find_first_not_of(
            "abcdefghijklmnopqrstuvwxyz0123456789-") != std::string::npos || !ids.insert(id).second)
            throw std::runtime_error("invalid --sym-solvers response");
        solvers.push_back({id, id, line.substr(tab + 1)});
    }
    if (solvers.empty()) throw std::runtime_error("Knor listed no symbolic solvers");
    return solvers;
}

using Command = std::vector<std::string>;

std::vector<SolverRun> parse_options(const Command& args, Options& o, const std::vector<SolverRun>& available,
                                     bool& help)
{
    cxxopts::Options cli("bench_sym_solvers", "Benchmark Knor symbolic solvers on HOA/eHOA inputs");
    cli.custom_help("[OPTIONS] FILE/DIRECTORY...");
    cli.add_options()
        ("h,help", "Show usage")
        ("all", "Select every symbolic solver (default)")
        ("knor", "Knor executable (default: sibling of this executable)", cxxopts::value<std::string>())
        ("repeat", "Minimum measured repetitions", cxxopts::value<int>(o.repeats))
        ("warmup", "Warm-up rounds", cxxopts::value<int>(o.warmups))
        ("min-solve-time", "Accumulated solve-time target in seconds", cxxopts::value<double>(o.min_solve_time))
        ("max-repeat", "Measured repetition cap", cxxopts::value<int>(o.max_repeats))
        ("quick", "One measured trial, no warm-up or adaptive sampling")
        ("timeout", "Solve deadline in seconds, zero disables", cxxopts::value<double>(o.timeout))
        ("safety-timeout", "Deadline for each other phase, zero disables", cxxopts::value<double>(o.safety_timeout))
        ("skip-after-timeouts", "Skip remaining rounds at this many measured solve timeouts", cxxopts::value<int>(o.skip_after_timeouts))
        ("bench-seed", "Schedule seed", cxxopts::value<uint64_t>(o.seed))
        ("sort", "Keep inputs sorted")
        ("bisim-game", "Apply bisimulation minimization")
        ("no-paritize", "Disallow acceptance conversions that add states")
        ("i,interactive", "Set up the roster and sampling, then show live and review tables")
        ("live", "Live table")
        ("review", "Keep the table open after finishing")
        ("heatmap", "Color timings by rank")
        ("plain", "Disable terminal UI and color")
        ("jsonl", "Trial and result report", cxxopts::value<std::string>(o.jsonl))
        ("csv", "Per-input and solver results", cxxopts::value<std::string>(o.csv))
        ("overwrite", "Allow replacing existing reports")
        ("label", "Label the benchmark", cxxopts::value<std::string>(o.label))
        ("artifacts", "Failure directory (empty disables)", cxxopts::value<std::string>(o.artifacts))
        ("exports", "Extraction directory", cxxopts::value<std::string>(o.exports))
        ("experiment", "Create a resumable experiment", cxxopts::value<std::string>(o.experiment))
        ("resume", "Resume a named experiment", cxxopts::value<std::string>(o.resume))
        ("input", "HOA/eHOA input", cxxopts::value<std::vector<std::string>>(o.inputs));
    cli.parse_positional({"input"});
    for (const auto& solver : available) cli.add_options("Symbolic solvers")(solver.id, solver.description);

    std::vector<const char*> argv;
    for (const auto& arg : args) argv.push_back(arg.c_str());
    const auto result = cli.parse(static_cast<int>(argv.size()), argv.data());
    help = result.count("help");
    if (help) {
        std::cout << cli.help() << '\n';
        return {};
    }
    if (!result.count("bench-seed")) o.seed = (uint64_t(std::random_device{}()) << 32) | std::random_device{}();
    if (result.count("quick")) {
        o.repeats = 1;
        o.warmups = 0;
        o.min_solve_time = 0;
    }
    o.sort = result.count("sort");
    o.bisim_game = result.count("bisim-game");
    o.paritize = !result.count("no-paritize");
    o.interactive = result.count("interactive");
    o.review = o.interactive || result.count("review");
    o.live = o.interactive || result.count("live") || o.review || result.count("heatmap");
    o.plain = result.count("plain");
    o.heatmap = result.count("heatmap");
    o.overwrite = result.count("overwrite");
    o.fresh_process = true;
    std::vector<SolverRun> selected;
    for (const auto& solver : available)
        if (result.count(solver.id)) selected.push_back(solver);
    return selected.empty() || result.count("all") ? available : selected;
}

void validate(const Options& o)
{
    if (o.repeats < 1 || o.warmups < 0 || o.max_repeats < o.repeats ||
        o.warmups > INT_MAX - o.max_repeats || o.skip_after_timeouts < 0)
        throw std::runtime_error("invalid repetition or timeout-skip setting");
    for (double seconds : {o.min_solve_time, o.timeout, o.safety_timeout})
        if (!std::isfinite(seconds) || seconds < 0) throw std::runtime_error("invalid time setting");
}

bool automaton(const fs::path& path)
{
    return path.extension() == ".hoa" || path.extension() == ".ehoa";
}

std::vector<std::string> inputs(const Options& o)
{
    std::set<std::string> paths;
    for (const auto& arg : o.inputs) {
        const auto input = fs::canonical(arg);
        if (fs::is_directory(input)) {
            for (const auto& entry : fs::recursive_directory_iterator(input))
                if (entry.is_regular_file() && automaton(entry.path())) paths.insert(fs::canonical(entry.path()).string());
        } else if (fs::is_regular_file(input) && automaton(arg)) paths.insert(input.string());
        else throw std::runtime_error("expected a HOA/eHOA file or directory: " + arg);
    }
    if (paths.empty()) throw std::runtime_error("no HOA/eHOA inputs");
    std::vector<std::string> result(paths.begin(), paths.end());
    if (!o.sort) {
        std::mt19937_64 rng(o.seed);
        std::shuffle(result.begin(), result.end(), rng);
    }
    return result;
}

std::optional<std::vector<SolverRun>> setup(Options& o, const std::vector<SolverRun>& available,
                                            const std::vector<SolverRun>& selected)
{
    ui::Terminal terminal;
    std::set<std::string> enabled;
    for (const auto& solver : selected) enabled.insert(solver.id);
    size_t cursor = 0;
    while (!quit) {
        int width, height;
        terminal.size(width, height);
        const auto rows = static_cast<size_t>(height - 6);
        const auto top = ui::keep_visible(0, cursor, available.size(), rows);
        std::vector<std::string> lines = {"Knor benchmark setup", "Space toggle | arrows select | Enter start | q cancel"};
        lines.push_back("r repeats " + std::to_string(o.repeats) + " | w warmups " + std::to_string(o.warmups) +
                        " | t timeout " + seconds_setting(o.timeout) + " | p target " + seconds_setting(o.min_solve_time));
        lines.push_back("b seed " + std::to_string(o.seed) + " | B bisim " + (o.bisim_game ? "on" : "off"));
        for (size_t i = top; i < available.size() && i < top + rows; ++i) {
            const auto& solver = available[i];
            lines.push_back(std::string(i == cursor ? "> " : "  ") + (enabled.count(solver.id) ? "[x] " : "[ ] ") +
                            solver.id + "  " + solver.description);
        }
        for (auto& line : lines) line = ui::fit(line, width);
        terminal.draw(lines);
        const auto key = terminal.read(100);
        if (key.is('q') || key.type == ui::Key::Escape || key.is(3)) return std::nullopt;
        if (key.type == ui::Key::Up && cursor) --cursor;
        if (key.type == ui::Key::Down && cursor + 1 < available.size()) ++cursor;
        if (key.is(' ')) {
            const auto& id = available[cursor].id;
            if (!enabled.erase(id)) enabled.insert(id);
        }
        if (key.is('B')) o.bisim_game = !o.bisim_game;
        if (key.is('r') || key.is('w') || key.is('t') || key.is('p') || key.is('b')) {
            std::string value;
            while (!quit) {
                auto edit = lines;
                edit.push_back(ui::fit("Enter new value: " + value, width));
                terminal.draw(edit, static_cast<int>(edit.size()), static_cast<int>(18 + value.size()));
                const auto digit = terminal.read(100);
                if (digit.type == ui::Key::Escape || digit.is(3)) break;
                if (digit.type == ui::Key::Backspace && !value.empty()) value.pop_back();
                if (digit.type == ui::Key::Char && value.size() < 20 &&
                    ((digit.ch >= '0' && digit.ch <= '9') || digit.is('.'))) value += char(digit.ch);
                if (digit.type != ui::Key::Enter) continue;
                if (!value.empty()) {
                    auto revised = o;
                    try {
                        size_t end = 0;
                        if (key.is('r')) revised.repeats = std::stoi(value, &end);
                        if (key.is('w')) revised.warmups = std::stoi(value, &end);
                        if (key.is('t')) revised.timeout = std::stod(value, &end);
                        if (key.is('p')) revised.min_solve_time = std::stod(value, &end);
                        if (key.is('b')) revised.seed = std::stoull(value, &end);
                        validate(revised);
                        if (end == value.size()) o = revised;
                    } catch (const std::exception&) {}
                }
                break;
            }
        }
        if (key.type == ui::Key::Enter && !enabled.empty()) {
            std::vector<SolverRun> result;
            for (const auto& solver : available) if (enabled.count(solver.id)) result.push_back(solver);
            return result;
        }
    }
    return std::nullopt;
}

std::string read_file(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot open " + path.string());
    return {std::istreambuf_iterator<char>(in), {}};
}

void save(const fs::path& path, const std::string& bytes)
{
    const auto temp = path.string() + ".tmp";
    std::ofstream out(temp, std::ios::binary);
    out << bytes;
    out.close();
    if (!out) throw std::runtime_error("cannot write " + temp);
    fs::rename(temp, path);
}

std::string host_identity()
{
    utsname host{};
    if (uname(&host) != 0) throw std::runtime_error("cannot identify host");
    return std::string(host.nodename) + '/' + host.sysname + '/' + host.release + '/' + host.machine;
}

class Experiment {
public:
    explicit Experiment(const fs::path& root) : root(root)
    {
        lock = open((root / "lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
        if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB) != 0) {
            if (lock >= 0) close(lock);
            throw std::runtime_error("cannot lock experiment " + root.string());
        }
    }
    ~Experiment() { close(lock); }
    const fs::path root;
private:
    int lock;
};

std::vector<std::string> frozen_args(const Options& o, const std::vector<SolverRun>& solvers,
                                     const std::vector<std::string>& paths)
{
    std::vector<std::string> args = {
        "--knor=" + o.knor, "--repeat=" + std::to_string(o.repeats), "--warmup=" + std::to_string(o.warmups),
        "--max-repeat=" + std::to_string(o.max_repeats), "--min-solve-time=" + json_number(o.min_solve_time),
        "--timeout=" + json_number(o.timeout), "--safety-timeout=" + json_number(o.safety_timeout),
        "--skip-after-timeouts=" + std::to_string(o.skip_after_timeouts), "--bench-seed=" + std::to_string(o.seed),
        "--label=" + o.label, "--exports=" + o.exports
    };
    if (o.bisim_game) args.push_back("--bisim-game");
    if (!o.paritize) args.push_back("--no-paritize");
    if (o.sort) args.push_back("--sort");
    for (const auto& solver : solvers) args.push_back("--" + solver.id);
    args.push_back("--");
    args.insert(args.end(), paths.begin(), paths.end());
    return args;
}

std::string manifest(const Options& o, const fs::path& exe, const std::vector<SolverRun>& available,
                     const std::vector<SolverRun>& selected, const std::vector<std::string>& paths)
{
    std::vector<std::string> args, roster, games;
    for (const auto& arg : frozen_args(o, selected, paths)) args.push_back(json_string(arg));
    for (const auto& solver : available) roster.push_back(Json().add("id", solver.id).add("description", solver.description).str());
    for (const auto& path : paths) games.push_back(Json().add("path", path).add("fingerprint", identity(path)).str());
    return Json().add("schema", 1).add("host", host_identity()).add("benchmark_fingerprint", identity(exe))
        .add("knor_fingerprint", identity(o.knor)).raw("arguments", json_array(args))
        .raw("registry", json_array(roster)).raw("inputs", json_array(games)).str() + '\n';
}

void check_report(const std::string& path, const Options& o, const fs::path& exe,
                  const std::vector<std::string>& paths)
{
    if (path.empty()) return;
    const auto target = fs::weakly_canonical(fs::absolute(path));
    auto same = [&](const fs::path& other) {
        return target == other || (fs::exists(target) && fs::equivalent(target, other));
    };
    if (same(exe) || same(o.knor) || std::any_of(paths.begin(), paths.end(), same))
        throw std::runtime_error("report would overwrite a benchmark binary or input: " + path);
    if (fs::exists(target) && !o.overwrite) throw std::runtime_error("report already exists: " + path);
    if (fs::exists(target) && !fs::is_regular_file(target))
        throw std::runtime_error("report target is not a regular file: " + path);
    if (!fs::is_directory(target.parent_path()))
        throw std::runtime_error("report directory does not exist: " + target.parent_path().string());
}

std::ofstream report_file(const std::string& path)
{
    if (path.empty()) return {};
    std::ofstream out(path);
    if (!out) throw std::runtime_error("cannot create report " + path);
    return out;
}

Json sample(const ProcessResult& r, const char* event, size_t game, const std::string& solver)
{
    const auto& t = r.trial;
    const auto seconds = [](double value) -> std::optional<double> {
        return value >= 0 && std::isfinite(value) ? std::optional<double>(value) : std::nullopt;
    };
    const auto bytes = [](uint64_t value) -> std::optional<uint64_t> {
        return value ? std::optional<uint64_t>(value) : std::nullopt;
    };
    return Json().add("event", event).add("game_index", game).add("solver", solver)
        .add("status", status_name(t.status))
        .add("failure_phase", t.failure_phase == Phase::None ? std::optional<std::string>() : phase_name(t.failure_phase))
        .add("verdict", r.verdict ? std::optional<int>(r.verdict) : std::nullopt)
        .add("exit_code", r.exit_code < 0 ? std::optional<int>() : r.exit_code)
        .add("signal", r.signal ? std::optional<int>(r.signal) : std::nullopt)
        .add("parse_seconds", seconds(t.parse)).add("construct_seconds", seconds(t.setup))
        .add("bisim_seconds", seconds(r.bisim)).add("solve_seconds", seconds(t.solve))
        .add("knor_total_seconds", seconds(r.total)).add("elapsed_seconds", seconds(r.elapsed))
        .add("trial_peak_rss_bytes", bytes(t.peak_rss)).add("solve_start_peak_rss_bytes", bytes(t.solve_start_rss))
        .add("solve_end_peak_rss_bytes", bytes(t.solve_end_rss)).add("message", t.message);
}

std::string csv_field(const std::string& value)
{
    std::string out = "\"";
    for (char c : value) {
        if (c == '"') out += '"';
        out += c;
    }
    return out + '"';
}

Status get_status(const Tree& event)
{
    const auto text = event.get<std::string>("status");
    for (auto status : {Status::Ok, Status::SetupError, Status::SolverError, Status::InvalidSolution,
                       Status::Timeout, Status::SafetyTimeout, Status::Crash, Status::Interrupted})
        if (text == status_name(status)) return status;
    throw std::runtime_error("invalid journal status");
}

Phase get_phase(const Tree& event)
{
    const auto text = event.get<std::string>("failure_phase");
    for (auto phase : {Phase::Load, Phase::Setup, Phase::Solve, Phase::Verify})
        if (text == phase_name(phase)) return phase;
    return Phase::None;
}

struct Metrics {
    std::vector<double> parse, construct, bisim, elapsed, total;
    uint64_t max_start_rss = 0;

    void add(const Tree& e)
    {
        auto field = [&](std::vector<double>& values, const char* key) {
            if (auto value = e.get_optional<double>(key)) values.push_back(*value);
        };
        field(parse, "parse_seconds");
        field(construct, "construct_seconds");
        field(bisim, "bisim_seconds");
        field(elapsed, "elapsed_seconds");
        field(total, "knor_total_seconds");
        max_start_rss = std::max(max_start_rss, e.get<uint64_t>("solve_start_peak_rss_bytes", 0));
    }
};

class Runner {
public:
    Runner(const Options& options, const std::vector<SolverRun>& roster, const std::vector<std::string>& paths,
           Experiment* experiment, std::ofstream& json, std::ofstream& csv)
        : o(options), solvers(roster), paths(paths), experiment(experiment), json(json), csv(csv)
    {
        if (o.live && !o.plain && ui::Terminal::available()) {
            auto screen = std::make_unique<LiveDisplay>(o, solvers, &quit);
            live = screen.get();
            display = std::move(screen);
        } else display = std::make_unique<PlainDisplay>(o, solvers);
        std::random_device random;
        run_id = hex64((uint64_t(random()) << 32) | random());
    }

    int run()
    {
        std::vector<std::string> ids;
        for (const auto& solver : solvers) ids.push_back(json_string(solver.id));
        event(Json().add("event", "metadata").add("schema", 1).add("label", o.label)
              .add("knor", o.knor).add("host", host_identity()).add("schedule_seed", o.seed)
              .add("planned", paths.size()).add("validation_solver", "tl").add("bisim_game", o.bisim_game)
              .add("paritize", o.paritize).add("repeat", o.repeats).add("warmup", o.warmups)
              .add("min_solve_time", o.min_solve_time).add("max_repeat", o.max_repeats)
              .add("timeout", o.timeout).add("safety_timeout", o.safety_timeout)
              .add("skip_after_timeouts", o.skip_after_timeouts).raw("solvers", json_array(ids)).str());
        if (csv.is_open()) csv << "game,input,fingerprint,solver,reference_verdict,status,failure_phase,samples,"
            "median_seconds,q1_seconds,q3_seconds,mad_seconds,mean_seconds,accumulated_solve_seconds,"
            "sampling_capped,solve_timeouts,skipped_timeouts,par2_seconds,median_parse_seconds,"
            "median_construct_seconds,median_bisim_seconds,median_elapsed_seconds,median_knor_total_seconds,"
            "max_trial_peak_rss_bytes,max_solve_start_peak_rss_bytes,max_solve_end_peak_rss_bytes\n";
        for (size_t i = 0; i < paths.size() && !quit; ++i) benchmark(i);
        display->stop_timer();
        if (!quit && live && o.review)
            live->review(progress("Finished. Browse, sort, extract, or press q to quit."), [this](size_t i) { extract(i); });
        display->close();
        const auto totals = compute_totals(games, paths.size(), solvers.size(), o.repeats, std::nullopt, o.timeout);
        for (size_t i = 0; i < solvers.size(); ++i) {
            const auto& t = totals.solvers[i];
            event(Json().add("event", "summary").add("solver", solvers[i].id).add("complete", t.complete)
                .add("failed", t.failed).add("planned", paths.size()).add("sum_medians_seconds", t.sum)
                .add("geometric_vbs_ratio", t.vbs_ratio()).add("vbs_wins", t.vbs_wins).add("vbs_ties", t.vbs_ties).str());
        }
        event(Json().add("event", "end").add("interrupted", bool(quit)).add("finished", done).str());
        RunDetails details;
        details.schedule_seed = o.seed;
        details.interrupted = quit;
        details.jsonl = o.jsonl;
        details.csv = o.csv;
        print_summary(std::cout, totals, solvers, details, ui::color_allowed(STDOUT_FILENO, o.plain));
        if (experiment) save(experiment->root / "status.json", Json().add("complete", done == paths.size())
            .add("finished", done).add("planned", paths.size()).str() + '\n');
        return quit ? 130 : (failed ? 1 : 0);
    }

private:
    const Options& o;
    const std::vector<SolverRun>& solvers;
    const std::vector<std::string>& paths;
    Experiment* experiment;
    std::ofstream& json;
    std::ofstream& csv;
    std::vector<Case> games;
    std::unique_ptr<Display> display;
    LiveDisplay* live = nullptr;
    size_t done = 0, exports = 0;
    bool failed = false;
    std::string run_id;

    void event(const std::string& e)
    {
        if (json.is_open()) {
            json << e << '\n' << std::flush;
            if (!json) throw std::runtime_error("cannot write JSONL report");
        }
    }

    Progress progress(const std::string& activity) const
    {
        return {games, paths.size(), done, paths.size(), activity};
    }

    void service(const std::string& activity)
    {
        display->update(progress(activity), true);
        while (!quit) {
            if (auto i = display->take_extract()) extract(*i);
            if (!display->paused()) break;
            display->wait();
            display->update(progress("Paused. Press Space to resume."), false);
        }
    }

    void extract(size_t i)
    {
        try {
            const auto& game = games.at(i);
            const auto dir = fs::path(o.exports) / run_id;
            fs::create_directories(dir);
            const auto ext = fs::path(game.path).extension().string();
            const auto path = dir / ("input-" + std::to_string(i) + "-" + std::to_string(++exports) + ext);
            fs::copy_file(game.path, path);
            const auto details = Json().add("event", "extract").add("game_index", i).add("input", game.path)
                .add("fingerprint", game.hash).add("path", path.string()).str();
            save(path.string() + ".json", details + '\n');
            event(details);
            display->notice("Saved " + path.string());
        } catch (const std::exception& error) {
            display->notice(std::string("Extraction failed: ") + error.what());
        }
    }

    ProcessResult trial(const Case& game, const std::string& id, int reference)
    {
        Command args{o.knor, "--benchmark-worker", "--real"};
        if (id.empty()) args.push_back("--tl");
        else args.push_back("--sym-solver=" + id);
        if (o.bisim_game) args.push_back("--bisim-game");
        if (!o.paritize) args.push_back("--no-paritize");
        args.push_back(game.path);
        auto r = run_process(args, o, quit, true);
        if (r.trial.status == Status::Ok && reference && r.verdict != reference) {
            r.trial.status = Status::InvalidSolution;
            r.trial.failure_phase = Phase::Verify;
            r.trial.message = "verdict differs from explicit TL (" + std::to_string(reference) + ")";
        }
        return r;
    }

    std::string artifact(const Case& game, const ProcessResult& r, const std::string& id, int round)
    {
        if (o.artifacts.empty() || r.trial.status == Status::Ok || r.trial.status == Status::Interrupted) return {};
        try {
            const auto dir = fs::path(o.artifacts) / run_id /
                (std::to_string(game.index) + "-" + id + "-" + std::to_string(round));
            fs::create_directories(dir);
            fs::copy_file(game.path, dir / fs::path(game.path).filename());
            save(dir / "stdout.log", r.output);
            save(dir / "stderr.log", r.errors);
            save(dir / "protocol.jsonl", r.protocol);
            save(dir / "failure.json", sample(r, "failure", game.index, id).str() + '\n');
            return dir.string();
        } catch (const std::exception& error) {
            std::cerr << "Cannot save failure artifact: " << error.what() << '\n';
            return {};
        }
    }

    void observe(const Tree& e, Cell& cell, Metrics& metrics, bool warmup)
    {
        const auto status = get_status(e);
        if (!e.get<bool>("executed")) {
            if (status == Status::Timeout) ++cell.skipped_timeouts;
        } else if (status == Status::Ok) {
            if (warmup) ++cell.warmups;
            else {
                cell.add_sample(e.get<double>("solve_seconds"));
                cell.extend_sampling(o);
                cell.max_trial_rss = std::max(cell.max_trial_rss, e.get<uint64_t>("trial_peak_rss_bytes", 0));
                cell.max_solve_rss = std::max(cell.max_solve_rss, e.get<uint64_t>("solve_end_peak_rss_bytes", 0));
                metrics.add(e);
            }
        } else if (status != Status::Interrupted && !(warmup && status == Status::Timeout)) {
            cell.failure = status;
            cell.failure_phase = get_phase(e);
            if (status == Status::Timeout) ++cell.solve_timeouts;
        }
        if (e.get<bool>("executed") && status != Status::Ok && status != Status::Interrupted) failed = true;
    }

    void results(const Case& game, const std::vector<Metrics>& metrics, int reference)
    {
        for (size_t i = 0; i < solvers.size(); ++i) {
            const auto& cell = game.cells[i];
            const auto& stats = cell.stats();
            const auto& m = metrics[i];
            const auto median = [](const std::vector<double>& values) -> std::optional<double> {
                return values.empty() ? std::nullopt : std::optional<double>(summarize(values).median);
            };
            const auto bytes = [](uint64_t count) -> std::optional<uint64_t> {
                return count ? std::optional<uint64_t>(count) : std::nullopt;
            };
            const std::vector<std::pair<const char*, std::optional<double>>> numbers = {
                {"median_seconds", stats.samples ? std::optional<double>(stats.median) : std::nullopt},
                {"q1_seconds", stats.samples ? std::optional<double>(stats.q1) : std::nullopt},
                {"q3_seconds", stats.samples ? std::optional<double>(stats.q3) : std::nullopt},
                {"mad_seconds", stats.samples ? std::optional<double>(stats.mad) : std::nullopt},
                {"mean_seconds", stats.samples ? std::optional<double>(stats.mean) : std::nullopt},
                {"accumulated_solve_seconds", cell.accumulated_solve()}
            };
            const std::vector<std::pair<const char*, std::optional<double>>> extra = {
                {"par2_seconds", cell.par2(o)}, {"median_parse_seconds", median(m.parse)},
                {"median_construct_seconds", median(m.construct)}, {"median_bisim_seconds", median(m.bisim)},
                {"median_elapsed_seconds", median(m.elapsed)}, {"median_knor_total_seconds", median(m.total)}
            };
            const std::vector<std::pair<const char*, std::optional<uint64_t>>> memory = {
                {"max_trial_peak_rss_bytes", bytes(cell.max_trial_rss)},
                {"max_solve_start_peak_rss_bytes", bytes(m.max_start_rss)},
                {"max_solve_end_peak_rss_bytes", bytes(cell.max_solve_rss)}
            };
            const auto status = game.status(i, o.repeats);
            const std::string phase = phase_name(cell.failure_phase);
            Json result;
            result.add("event", "result").add("game_index", game.index).add("input", game.path)
                .add("fingerprint", game.hash).add("solver", solvers[i].id).add("status", status)
                .add("failure_phase", phase.empty() ? std::optional<std::string>() : phase)
                .add("reference_verdict", reference ? std::optional<int>(reference) : std::nullopt)
                .add("samples", stats.samples);
            if (csv.is_open()) {
                csv << csv_field(game.name) << ',' << csv_field(game.path) << ',' << game.hash << ',' << solvers[i].id
                    << ',' << (reference ? std::to_string(reference) : "") << ',' << status << ',' << phase << ',' << stats.samples;
            }
            for (const auto& [name, value] : numbers) {
                result.add(name, value);
                if (csv.is_open()) csv << ',' << (value ? json_number(*value) : "");
            }
            result.add("sampling_capped", cell.capped(o)).add("solve_timeouts", cell.solve_timeouts)
                .add("skipped_timeouts", cell.skipped_timeouts);
            if (csv.is_open()) csv << ',' << (cell.capped(o) ? "true" : "false") << ',' << cell.solve_timeouts << ',' << cell.skipped_timeouts;
            for (const auto& [name, value] : extra) {
                result.add(name, value);
                if (csv.is_open()) csv << ',' << (value ? json_number(*value) : "");
            }
            for (const auto& [name, value] : memory) {
                result.add(name, value);
                if (csv.is_open()) csv << ',' << (value ? std::to_string(*value) : "");
            }
            if (csv.is_open()) {
                csv << '\n' << std::flush;
                if (!csv) throw std::runtime_error("cannot write CSV report");
            }
            event(result.str());
        }
    }

    void benchmark(size_t index)
    {
        Case& game = games.emplace_back();
        game.index = index;
        game.path = paths[index];
        game.name = fs::path(game.path).filename().string();
        game.hash = identity(game.path);
        game.cells.resize(solvers.size());
        std::vector<Metrics> metrics(solvers.size());
        event(Json().add("event", "game").add("game_index", index).add("input", game.path)
              .add("fingerprint", game.hash).str());
        fs::path dir;
        if (experiment) {
            dir = experiment->root / "journal" / std::to_string(index);
            fs::create_directories(dir);
        }
        const auto reference_file = dir / "reference.json";
        std::string line;
        if (experiment && fs::exists(reference_file)) line = read_file(reference_file);
        else {
            service(game.name + " | explicit TL validation");
            if (quit) return;
            const auto r = trial(game, "", 0);
            line = sample(r, "reference", index, "tl").add("artifact", artifact(game, r, "tl", -1)).str();
            if (experiment && !quit) save(reference_file, line);
        }
        event(line);
        const auto reference_event = parse_json(line);
        const auto status = get_status(reference_event);
        const auto reference = reference_event.get<int>("verdict", 0);
        if (quit) return;
        if (status != Status::Ok) {
            failed = true;
            game.error = "explicit TL reference failed";
            for (auto& cell : game.cells) {
                cell.failure = status;
                cell.failure_phase = get_phase(reference_event);
            }
            results(game, metrics, 0);
            display->completed(game, paths.size());
            ++done;
            return;
        }
        for (int round = 0; !quit && round < o.warmups + o.max_repeats; ++round) {
            const bool warmup = round < o.warmups;
            const int repetition = warmup ? round + 1 : round - o.warmups + 1;
            std::vector<size_t> order(solvers.size());
            std::iota(order.begin(), order.end(), 0);
            std::mt19937_64 rng(round_seed(o.seed, std::stoull(game.hash, nullptr, 16) ^ index, round));
            std::shuffle(order.begin(), order.end(), rng);
            auto eligible = [&](size_t i) { return warmup || repetition <= game.cells[i].target(o.repeats); };
            if (std::none_of(order.begin(), order.end(), eligible)) break;

            const auto checkpoint = dir / ("round-" + std::to_string(round) + ".jsonl");
            const bool replay = experiment && fs::exists(checkpoint);
            std::istringstream saved(replay ? read_file(checkpoint) : "");
            std::string round_events;
            for (size_t i : order) {
                if (!eligible(i)) continue;
                if (replay) {
                    if (!std::getline(saved, line)) throw std::runtime_error("incomplete round checkpoint");
                } else {
                    service(game.name + " | " + solvers[i].id + (warmup ? " | warm-up " : " | repeat ") + std::to_string(repetition));
                    if (quit) break;
                    auto& cell = game.cells[i];
                    const bool timed_out = cell.failure == Status::Timeout && o.skip_after_timeouts > 0 &&
                        cell.solve_timeouts >= o.skip_after_timeouts;
                    const bool executed = !timed_out && (!cell.failure || cell.failure == Status::Timeout);
                    ProcessResult r;
                    if (executed) r = trial(game, solvers[i].id, reference);
                    else {
                        r.trial.status = *cell.failure;
                        r.trial.failure_phase = cell.failure_phase;
                    }
                    line = sample(r, "sample", index, solvers[i].id).add("round", repetition)
                        .add("phase", warmup ? "warmup" : "measured").add("executed", executed)
                        .add("skip_reason", timed_out ? "timeout_limit" : (!executed ? "previous_failure" : ""))
                        .add("artifact", executed ? artifact(game, r, solvers[i].id, round) : "").str();
                }
                event(line);
                round_events += line + '\n';
                const auto e = parse_json(line);
                if (e.get<std::string>("solver") != solvers[i].id || e.get<int>("round") != repetition)
                    throw std::runtime_error("round checkpoint does not match schedule");
                observe(e, game.cells[i], metrics[i], warmup);
            }
            if (replay && std::getline(saved, line)) throw std::runtime_error("extra checkpoint records");
            if (experiment && !replay && !quit) save(checkpoint, round_events);
        }
        if (quit) return;
        results(game, metrics, reference);
        display->completed(game, paths.size());
        ++done;
    }
};

int execute(Command args, const fs::path& exe)
{
    ui::InterruptGuard signals(&quit);
    Options o;
    o.knor = (exe.parent_path() / "knor").string();
    std::unique_ptr<Experiment> experiment;
    if (args.size() >= 2 && (args[1] == "--resume" || args[1].rfind("--resume=", 0) == 0)) {
        const bool separate = args[1] == "--resume";
        const size_t next = separate ? 3 : 2;
        if (args.size() < next || args.size() > next + 1 || (args.size() == next + 1 && args[next] != "--plain"))
            throw std::runtime_error("use --resume DIR with optional --plain");
        const bool plain = args.size() == next + 1;
        experiment = std::make_unique<Experiment>(fs::canonical(separate ? args[2] : args[1].substr(9)));
        const auto plan_path = experiment->root / "plan.json";
        if (read_file(experiment->root / "plan.fingerprint") != identity(plan_path) + '\n')
            throw std::runtime_error("experiment plan changed");
        const auto plan = parse_json(read_file(plan_path));
        args.resize(1);
        if (plain) args.push_back("--plain");
        for (const auto& arg : plan.get_child("arguments")) args.push_back(arg.second.get_value<std::string>());
    }
    for (size_t i = 1; i < args.size() && args[i] != "--"; ++i) {
        if (args[i] == "--knor" && i + 1 < args.size()) o.knor = args[++i];
        else if (args[i].rfind("--knor=", 0) == 0) o.knor = args[i].substr(7);
    }
    const bool wants_help = std::find(args.begin() + 1, args.end(), "--help") != args.end() ||
                            std::find(args.begin() + 1, args.end(), "-h") != args.end();
    std::vector<SolverRun> available;
    if (!wants_help || fs::is_regular_file(o.knor)) {
        o.knor = fs::canonical(o.knor).string();
        available = discover(o);
    }
    bool help;
    auto solvers = parse_options(args, o, available, help);
    if (help) return 0;
    validate(o);
    if (!o.resume.empty()) throw std::runtime_error("--resume must be the first option");
    if (o.interactive && !o.plain && ui::Terminal::available()) {
        const auto selected = setup(o, available, solvers);
        if (!selected) return quit ? 130 : 0;
        solvers = *selected;
    }
    const auto paths = inputs(o);
    if (!o.experiment.empty()) {
        if (!o.jsonl.empty() || !o.csv.empty()) throw std::runtime_error("a named experiment writes its own reports");
        if (!fs::create_directory(o.experiment)) throw std::runtime_error("experiment already exists; use --resume");
        experiment = std::make_unique<Experiment>(fs::canonical(o.experiment));
        save(experiment->root / "plan.json", manifest(o, exe, available, solvers, paths));
        save(experiment->root / "plan.fingerprint", identity(experiment->root / "plan.json") + '\n');
    } else if (experiment && read_file(experiment->root / "plan.json") != manifest(o, exe, available, solvers, paths)) {
        throw std::runtime_error("experiment inputs, binaries, host, solver registry, or settings changed");
    }
    if (experiment) {
        o.jsonl = (experiment->root / "results.jsonl").string();
        o.csv = (experiment->root / "results.csv").string();
        o.artifacts = (experiment->root / "failures").string();
        o.overwrite = true;
    }
    if (!o.jsonl.empty() && !o.csv.empty() && (fs::weakly_canonical(o.jsonl) == fs::weakly_canonical(o.csv) ||
        (fs::exists(o.jsonl) && fs::exists(o.csv) && fs::equivalent(o.jsonl, o.csv))))
        throw std::runtime_error("CSV and JSONL must use different files");
    check_report(o.jsonl, o, exe, paths);
    check_report(o.csv, o, exe, paths);
    auto json = report_file(o.jsonl);
    auto csv = report_file(o.csv);
    return Runner(o, solvers, paths, experiment.get(), json, csv).run();
}

}
}

int main(int argc, char** argv)
{
    try {
        const bench::Command args(argv, argv + argc);
        fs::path path = argv[0];
        if (!path.has_parent_path() && !fs::exists(path)) {
            const char* env = std::getenv("PATH");
            std::istringstream search(env ? env : "");
            for (std::string dir; std::getline(search, dir, ':');) {
                const auto candidate = fs::path(dir) / path;
                if (access(candidate.c_str(), X_OK) == 0 && fs::is_regular_file(candidate)) {
                    path = candidate;
                    break;
                }
            }
        }
        return bench::execute(args, fs::canonical(path));
    } catch (const std::exception& error) {
        std::cerr << "bench_sym_solvers: " << error.what() << '\n';
        return bench::quit ? 130 : 3;
    }
}
