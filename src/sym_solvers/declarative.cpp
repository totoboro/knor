#include "declarative.hpp"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <map>
#include <numeric>
#include <stdexcept>
#include <vector>

#include "bddtools.hpp"
#include "symgame.hpp"

using namespace sylvan;

namespace {

using Root = BddRoot;

struct Edge {
    size_t target;
    Root actions;
};

struct Vertex {
    unsigned owner;
    unsigned priority;
    Root states;
    std::vector<Edge> edges;
};

// Read the three phases of a round directly from the transition BDD. Each
// distinct residual after an input is an Even vertex. Each residual after an
// output is a deterministic vertex carrying that transition's priority.
std::vector<Vertex> make_arena(const SymGame& game)
{
    const auto first_cap = game.priobits + game.statebits + game.uap_count;
    const auto first_pns = first_cap + game.cap_count;
    std::vector<Vertex> arena;
    std::map<MTBDD, size_t> state_ids, input_ids, target_ids;
    std::vector<uint8_t> bits(game.statebits);
    for (auto residual = mtbdd_enum_all_first(game.trans, game.s_vars, bits.data(), nullptr);
         residual != mtbdd_false;
         residual = mtbdd_enum_all_next(game.trans, game.s_vars, bits.data(), nullptr)) {
        const Root state(sylvan_cube(game.s_vars, bits.data()));
        state_ids.emplace(state, arena.size());
        arena.push_back({1, 0, state, {}});
        for (auto input : BDDTools::collectSubroots(residual, first_cap)) {
            input_ids.emplace(input, 0);
        }
    }
    if (arena.empty()) throw std::logic_error("declarative solver: empty arena");
    for (auto& [input, id] : input_ids) {
        id = arena.size();
        arena.push_back({0, 0, Root(), {}});
        for (auto target : BDDTools::collectSubroots(input, first_pns)) {
            target_ids.emplace(target, 0);
        }
    }
    std::vector<uint8_t> valuation(game.priobits + game.statebits);
    for (auto& [target, id] : target_ids) {
        id = arena.size();
        sylvan_sat_one(target, game.pns_vars, valuation.data());
        unsigned priority = 0;
        for (int i = 0; i < game.priobits; ++i) {
            priority = 2 * priority + valuation[i];
        }
        for (int i = 0; i < game.statebits; ++i) bits[i] = valuation[game.priobits + i];
        const auto next = sylvan_cube(game.s_vars, bits.data());
        arena.push_back({1, priority, Root(), {{state_ids.at(next), Root()}}});
    }

    for (auto residual = mtbdd_enum_all_first(game.trans, game.s_vars, bits.data(), nullptr);
         residual != mtbdd_false;
         residual = mtbdd_enum_all_next(game.trans, game.s_vars, bits.data(), nullptr)) {
        const Root state(sylvan_cube(game.s_vars, bits.data()));
        auto& edges = arena[state_ids.at(state)].edges;
        for (auto input : BDDTools::collectSubroots(residual, first_cap)) {
            const Root aps(BDDTools::pathsToSubroot(residual, first_cap, input));
            edges.push_back({input_ids.at(input), Root(sylvan_and(state, aps))});
        }
    }
    for (const auto& [input, id] : input_ids) {
        const Root histories(BDDTools::pathsToSubroot(game.trans, first_cap, input));
        for (auto target : BDDTools::collectSubroots(input, first_pns)) {
            const Root aps(BDDTools::pathsToSubroot(input, first_pns, target));
            arena[id].edges.push_back({target_ids.at(target), Root(sylvan_and(histories, aps))});
        }
    }
    return arena;
}

MTBDD vertex_cube(MTBDD vars, size_t width, size_t vertex)
{
    std::vector<uint8_t> bits(width);
    for (auto& bit : bits) {
        bit = vertex & 1;
        vertex >>= 1;
    }
    return sylvan_cube(vars, bits.data());
}

} // namespace

SymDeclarativeSolver::Result SymDeclarativeSolver::solve()
{
    using Clock = std::chrono::steady_clock;
    const auto timestamp = [&] { return verbose ? Clock::now() : Clock::time_point{}; };
    const auto ms = [](auto duration) { return std::chrono::duration<double, std::milli>(duration).count(); };
    const auto start = timestamp();
    const auto arena = make_arena(game);
    const auto after_arena = timestamp();
    size_t width = 1;
    for (auto n = arena.size() - 1; n >>= 1;) ++width;
    uint32_t next_var = 2 * (game.priobits + game.statebits) + game.uap_count + game.cap_count;
    Root x_vars(mtbdd_set_empty()), y_vars(mtbdd_set_empty()), z_vars(mtbdd_set_empty());
    Root x_to_z(mtbdd_map_empty()), y_to_z(mtbdd_map_empty()), y_to_x(mtbdd_map_empty()),
        x_to_y(mtbdd_map_empty()), swap_xy(mtbdd_map_empty());
    for (size_t i = 0; i < width; ++i) {
        const auto xi = next_var++, yi = next_var++, zi = next_var++;
        x_vars = mtbdd_set_add(x_vars, xi);
        y_vars = mtbdd_set_add(y_vars, yi);
        z_vars = mtbdd_set_add(z_vars, zi);
        x_to_z = mtbdd_map_add(x_to_z, xi, sylvan_ithvar(zi));
        y_to_z = mtbdd_map_add(y_to_z, yi, sylvan_ithvar(zi));
        y_to_x = mtbdd_map_add(y_to_x, yi, sylvan_ithvar(xi));
        x_to_y = mtbdd_map_add(x_to_y, xi, sylvan_ithvar(yi));
        swap_xy = mtbdd_map_add(swap_xy, xi, sylvan_ithvar(yi));
        swap_xy = mtbdd_map_add(swap_xy, yi, sylvan_ithvar(xi));
    }

    Result result;
    result.family = sylvan_true;
    std::vector<Root> vertices, even_wins(arena.size());
    std::map<unsigned, Root> priorities, bad_starts;
    const auto first_param = next_var;
    std::vector<uint32_t> param_ids, first_edge_param(arena.size());

    // A vertex with a single successor has the same winner as its successor.
    // Share the region bit across each such group.
    std::vector<size_t> representative(arena.size());
    std::iota(representative.begin(), representative.end(), 0);
    const auto find = [&](size_t v) {
        while (v != representative[v]) {
            v = representative[v] = representative[representative[v]];
        }
        return v;
    };
    for (size_t i = 0; i < arena.size(); ++i) {
        if (arena[i].edges.size() == 1) {
            representative[find(i)] = find(arena[i].edges.front().target);
        }
    }
    // Allocate parameters in graph order to keep related choices close.
    std::vector<size_t> order, pending;
    std::vector<bool> seen(arena.size());
    for (size_t i = 0; i < arena.size(); ++i) {
        pending.push_back(i);
        while (!pending.empty()) {
            const auto v = pending.back();
            pending.pop_back();
            if (seen[v]) continue;
            seen[v] = true;
            order.push_back(v);
            for (const auto& edge : arena[v].edges) pending.push_back(edge.target);
        }
    }
    for (auto i : order) {
        const auto root = find(i);
        const size_t count = arena[i].edges.size() > 1 ? arena[i].edges.size() : 0;
        if (count + next_var >= (1u << 24)) {
            throw std::length_error("declarative solver: too many BDD variables");
        }
        if (even_wins[root] == sylvan_false) even_wins[root] = sylvan_ithvar(next_var++);
        even_wins[i] = even_wins[root];
        first_edge_param[i] = next_var;
        next_var += count;
    }
    for (size_t i = 0; i < arena.size(); ++i) {
        vertices.emplace_back(vertex_cube(x_vars, width, i));
        const auto priority = arena[i].priority;
        priorities[priority] = sylvan_or(priorities[priority], vertices.back());
        const auto winner_is_opposite = priority & 1 ? MTBDD(even_wins[i]) : sylvan_not(even_wins[i]);
        const Root start_vertex(sylvan_and(vertices.back(), winner_is_opposite));
        bad_starts[priority] = sylvan_or(bad_starts[priority], start_vertex);
    }
    for (uint32_t id = first_param; id < next_var; ++id) param_ids.push_back(id);
    result.parameters = mtbdd_set_fromarray(param_ids.data(), param_ids.size());

    std::array<Root, 2> compatible;
    Root adjacency;
    for (auto i : order) {
        const auto& vertex = arena[i];
        const auto a = vertex.owner;
        const Root owner_wins(a == 0 ? MTBDD(even_wins[i]) : sylvan_not(even_wins[i]));
        Root has_move;
        auto edge_param = first_edge_param[i];
        for (const auto& edge : vertex.edges) {
            const Root target_won(a == 0 ? MTBDD(even_wins[edge.target]) : sylvan_not(even_wins[edge.target]));
            const Root selected(vertex.edges.size() == 1 ? MTBDD(owner_wins) : sylvan_ithvar(edge_param++));
            Root constraint(sylvan_and(owner_wins, target_won));
            constraint = sylvan_or(sylvan_not(selected), constraint);
            result.family = sylvan_and(result.family, constraint);
            constraint = sylvan_or(owner_wins, sylvan_not(target_won));
            result.family = sylvan_and(result.family, constraint);
            has_move = sylvan_or(has_move, selected);

            const Root target(sylvan_compose(vertices[edge.target], x_to_y));
            const Root pair(sylvan_and(vertices[i], target));
            adjacency = sylvan_or(adjacency, pair);
            // Given the local constraints, a path starting in W_a stays
            // there. Omit region bits from the edges and check W_a only
            // at the start of each potential bad cycle.
            const Root allowed(vertex.edges.size() == 1 ? MTBDD(pair) : sylvan_and(pair, selected));
            compatible[a] = sylvan_or(compatible[a], allowed);
            compatible[1 - a] = sylvan_or(compatible[1 - a], pair);
            const Root actions(sylvan_and(selected, edge.actions));
            result.strategy_choices[a] = sylvan_or(result.strategy_choices[a], actions);
        }
        const Root nonempty(sylvan_or(sylvan_not(owner_wins), has_move));
        result.family = sylvan_and(result.family, nonempty);
    }
    const auto after_local = timestamp();

    // Knor uses maximum parity. A priority k of the wrong parity is losing
    // exactly when a k-vertex has a nonempty return path in the <= k subgraph.
    // Compose x->z with z->y, abstracting z but keeping the edge selectors.
    const auto extend = [&](MTBDD paths) {
        const Root xz(sylvan_compose(paths, y_to_z));
        const Root zy(sylvan_compose(paths, x_to_z));
        const Root xy(sylvan_and_exists(xz, zy, z_vars));
        return sylvan_or(paths, xy);
    };
    Root threshold;
    for (const auto& [priority, layer] : priorities) {
        const auto priority_start = timestamp();
        threshold = sylvan_or(threshold, layer);
        const Root target_threshold(sylvan_compose(threshold, x_to_y));
        Root static_reach(sylvan_and(adjacency, threshold));
        static_reach = sylvan_and(static_reach, target_threshold);
        for (auto extended = extend(static_reach); extended != static_reach; extended = extend(static_reach)) {
            static_reach = extended;
        }
        // A bad cycle stays in an SCC containing a vertex of this priority.
        // Prune using the fixed game graph before composing selector BDDs.
        const Root reverse(sylvan_compose(static_reach, swap_xy));
        const Root mutual(sylvan_and(static_reach, reverse));
        const Root target_layer(sylvan_compose(layer, x_to_y));
        const Root relevant(sylvan_and_exists(mutual, target_layer, y_vars));
        Root reach(sylvan_and(compatible[1 - (priority & 1)], mutual));
        reach = sylvan_and(reach, relevant);
        const auto after_static = timestamp();
        Clock::duration compose_time{}, check_time{};
        size_t rounds = 0, peak_reach_nodes = 0;
        while (reach != sylvan_false) {
            if (verbose) {
                ++rounds;
                peak_reach_nodes = std::max(peak_reach_nodes, sylvan_nodecount(reach));
            }
            const auto check_start = timestamp();
            // Identifying y with x selects exactly the nonempty return paths.
            const Root diagonal(sylvan_compose(reach, y_to_x));
            const Root bad(sylvan_and_exists(bad_starts.at(priority), diagonal, x_vars));
            result.family = sylvan_and(result.family, sylvan_not(bad));
            const auto compose_start = timestamp();
            const auto extended = extend(reach);
            if (verbose) {
                check_time += compose_start - check_start;
                compose_time += Clock::now() - compose_start;
            }
            if (extended == reach) break;
            reach = extended;
        }
        if (verbose) {
            std::cerr << "Declarative priority " << priority << ": static_ms=" << ms(after_static - priority_start)
                      << " check_ms=" << ms(check_time) << " compose_ms=" << ms(compose_time)
                      << " rounds=" << rounds << " peak_reach_nodes=" << peak_reach_nodes
                      << " family_nodes=" << sylvan_nodecount(result.family) << '\n';
        }
    }
    if (result.family == sylvan_false) {
        throw std::logic_error("declarative solver: parity game constraints are unsatisfiable");
    }

    // Prefer true whenever the remaining formula stays satisfiable. With a
    // unique winning partition, this yields an inclusion-maximal pair.
    const auto before_model = timestamp();
    Root model(mtbdd_map_empty());
    Root remaining(result.family);
    for (uint32_t id = first_param; id < next_var; ++id) {
        const Root var(sylvan_ithvar(id));
        const Root with_move(sylvan_and_exists(remaining, var, var));
        const bool enabled = with_move != sylvan_false;
        model = mtbdd_map_add(model, id, enabled ? sylvan_true : sylvan_false);
        remaining = enabled ? MTBDD(with_move) : sylvan_and_exists(remaining, sylvan_not(var), var);
    }
    for (size_t i = 0; i < arena.size(); ++i) {
        const auto winner = sylvan_compose(even_wins[i], model) == sylvan_true ? 0 : 1;
        result.winning_states[winner] = sylvan_or(result.winning_states[winner], arena[i].states);
    }
    for (unsigned a = 0; a < 2; ++a) {
        result.strategies[a] = sylvan_compose(result.strategy_choices[a], model);
    }
    if (verbose) {
        const auto after_model = Clock::now();
        const auto edges = std::accumulate(arena.begin(), arena.end(), size_t{0},
            [](size_t count, const Vertex& vertex) { return count + vertex.edges.size(); });
        std::cerr << "Declarative summary: vertices=" << arena.size() << " edges=" << edges
                  << " parameters=" << param_ids.size() << " arena_ms=" << ms(after_arena - start)
                  << " local_ms=" << ms(after_local - after_arena) << " model_ms=" << ms(after_model - before_model)
                  << " family_nodes=" << sylvan_nodecount(result.family) << '\n';
    }
    return result;
}

bool SymDeclarativeSolver::run()
{
    const auto result = solve();
    game.strategies = result.strategies[0];
    const Root initial(BDDTools::encode_state(0, game.s_vars));
    return sylvan_and(result.winning_states[0], initial) != sylvan_false;
}
