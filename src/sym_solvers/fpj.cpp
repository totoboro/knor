/**
 * Symbolic FPJ, adapted to Knor's input/output game encoding.
 *
 * Oebele Lijzenga and Tom van Dijk, Symbolic Parity Game Solvers that Yield
 * Winning Strategies, GandALF 2020, Section 3.4 and Algorithm 2.
 * https://doi.org/10.4204/EPTCS.326.2
 * Reference Python implementation by Oebele Lijzenga:
 * https://github.com/olijzenga/bdd-parity-game-solver/blob/v1.1/src/fpj.py
 * https://github.com/olijzenga/bdd-parity-game-solver/blob/master/src/fpj.py
 * Original FPJ: Ruben Lapauw, Maurice Bruynooghe and Marc Denecker,
 * Improving Parity Game Solvers with Justifications, VMCAI 2020.
 * https://doi.org/10.1007/978-3-030-39322-9_21
 */

#include "fpj.hpp"

#include <cstddef>
#include <iostream>
#include <vector>

#include "bddtools.hpp"
#include "symgame.hpp"

namespace {

using namespace sylvan;

// Root intermediate results across Sylvan calls that can trigger collection.
class Root {
public:
    explicit Root(MTBDD value = sylvan_false) : value(value) { mtbdd_protect(&this->value); }
    Root(const Root& other) : Root(other.value) {}
    ~Root() { mtbdd_unprotect(&value); }
    Root& operator=(const Root&) = default;
    Root& operator=(MTBDD next) { value = next; return *this; }
    operator MTBDD() const { return value; }

private:
    MTBDD value;
};

// A split arena represented by three BDDs, using only the variables already
// in SymGame. Odd chooses an input at s, Even chooses an output at (s,u),
// and (p',s') records the resulting priority before returning to state s'.
// The first two phases have priority zero. Keeping them distinct preserves
// FPJ's dependency graph and makes the controller strategy independent of
// the incoming priority, which Knor's controller does not store.
struct Vertices {
    Root states;
    Root inputs;
    Root targets;

    bool empty() const {
        return states == sylvan_false && inputs == sylvan_false && targets == sylvan_false;
    }
};

class FPJ {
public:
    explicit FPJ(const SymGame& game)
        : game(game),
          outputAndTarget(mtbdd_set_addall(game.cap_vars, game.pns_vars)),
          toTarget(mtbdd_map_empty()),
          priorities(game.maxprio + 1),
          lower(game.maxprio + 1)
    {
        auto current = game.ps_vars;
        auto next = game.pns_vars;
        while (!mtbdd_set_isempty(current)) {
            Root var(sylvan_ithvar(mtbdd_set_first(next)));
            toTarget = mtbdd_map_add(toTarget, mtbdd_set_first(current), var);
            current = mtbdd_set_next(current);
            next = mtbdd_set_next(next);
        }

        universe.inputs = sylvan_exists(game.trans, outputAndTarget);
        universe.states = sylvan_exists(universe.inputs, game.uap_vars);
        universe.targets = sylvan_project(game.trans, game.pns_vars);

        // The two decision phases have priority 0. Target vertices use the
        // actual priority on the transition, stored in the next-priority bits.
        Root oddBit(sylvan_ithvar(game.priobits - 1));
        oddBit = sylvan_compose(oddBit, toTarget);
        evenTargets = sylvan_and(universe.targets, sylvan_not(oddBit));
        for (int p = 0; p <= game.maxprio; ++p) {
            Root cube(BDDTools::encode_prio(p, game.priobits));
            cube = sylvan_compose(cube, toTarget);
            priorities[p] = sylvan_and(universe.targets, cube);
            if (p < game.maxprio) lower[p + 1] = sylvan_or(lower[p], priorities[p]);
        }
        estimate = universe;
        estimate.targets = evenTargets;
    }

    std::size_t solve()
    {
        std::size_t iterations = 0;
        for (auto pending = unjustified(); !pending.empty(); pending = unjustified()) {
            int priority = 0;
            while (true) {
                Root atPriority(sylvan_and(pending.targets, priorities[priority]));
                if (atPriority != sylvan_false ||
                    (priority == 0 && (pending.states != sylvan_false || pending.inputs != sylvan_false))) {
                    pending.targets = atPriority;
                    break;
                }
                ++priority;
            }
            if (priority != 0) {
                pending.states = sylvan_false;
                pending.inputs = sylvan_false;
            }

            const auto next = oneStep();
            Vertices changed;
            changed.states = sylvan_xor(next.states, estimate.states);
            changed.states = sylvan_and(changed.states, pending.states);
            changed.inputs = sylvan_xor(next.inputs, estimate.inputs);
            changed.inputs = sylvan_and(changed.inputs, pending.inputs);
            changed.targets = sylvan_xor(next.targets, estimate.targets);
            changed.targets = sylvan_and(changed.targets, pending.targets);

            if (changed.empty()) {
                justify(pending);
            } else {
                const auto reset = reaches(changed);
                // Reset lower-priority vertices that depended on a changed
                // estimate, preserve higher priorities, and flip this batch.
                if (priority % 2 != 0) {
                    estimate.states = sylvan_or(estimate.states, reset.states);
                    estimate.inputs = sylvan_or(estimate.inputs, reset.inputs);
                }
                Root resetLower(sylvan_and(reset.targets, lower[priority]));
                if (priority % 2 == 0) {
                    resetLower = sylvan_and(resetLower, sylvan_not(evenTargets));
                    estimate.targets = sylvan_and(estimate.targets, sylvan_not(resetLower));
                } else {
                    resetLower = sylvan_and(resetLower, evenTargets);
                    estimate.targets = sylvan_or(estimate.targets, resetLower);
                }
                estimate.states = sylvan_xor(estimate.states, changed.states);
                estimate.inputs = sylvan_xor(estimate.inputs, changed.inputs);
                estimate.targets = sylvan_xor(estimate.targets, changed.targets);

                justification.states = sylvan_and(justification.states, sylvan_not(reset.states));
                justification.inputs = sylvan_and(justification.inputs, sylvan_not(reset.inputs));
                justification.targets = sylvan_and(justification.targets, sylvan_not(reset.targets));
                justify(changed);
            }
            ++iterations;
        }
        return iterations;
    }

    bool installStrategy(SymGame& result) const
    {
        Root initial(BDDTools::encode_state(0, game.s_vars));
        // State 0 in the first phase is the initial priority-0 vertex.
        if (sylvan_and(initial, estimate.states) == sylvan_false) return false;

        // Keep only justified moves at Even-owned vertices won by Even,
        // then remove the next-priority and next-state variables.
        result.strategies = sylvan_and_exists(justification.inputs, estimate.inputs, game.pns_vars);
        return true;
    }

private:
    Vertices unjustified() const
    {
        Vertices result;
        result.states = sylvan_exists(justification.states, game.uap_vars);
        result.states = sylvan_and(universe.states, sylvan_not(result.states));
        result.inputs = sylvan_exists(justification.inputs, outputAndTarget);
        result.inputs = sylvan_and(universe.inputs, sylvan_not(result.inputs));
        result.targets = sylvan_and(universe.targets, sylvan_not(justification.targets));
        return result;
    }

    Vertices oneStep() const
    {
        Vertices result;
        // Odd can choose any legal input. Even can choose a legal output.
        // Across both phases this is the universal-input/existential-output
        // predecessor, with a separate estimate for each phase.
        Root oddInput(sylvan_and(universe.inputs, sylvan_not(estimate.inputs)));
        result.states = sylvan_exists(oddInput, game.uap_vars);
        result.states = sylvan_and(universe.states, sylvan_not(result.states));
        result.inputs = sylvan_and_exists(game.trans, estimate.targets, outputAndTarget);
        result.targets = sylvan_compose(estimate.states, toTarget);
        result.targets = sylvan_and(result.targets, universe.targets);
        return result;
    }

    Vertices reaches(const Vertices& changed) const
    {
        auto reached = changed;
        while (true) {
            Vertices next;
            next.states = sylvan_and_exists(justification.states, reached.inputs, game.uap_vars);
            next.inputs = sylvan_and_exists(justification.inputs, reached.targets, outputAndTarget);
            next.targets = sylvan_compose(reached.states, toTarget);
            next.targets = sylvan_and(next.targets, justification.targets);
            next.states = sylvan_or(next.states, reached.states);
            next.inputs = sylvan_or(next.inputs, reached.inputs);
            next.targets = sylvan_or(next.targets, reached.targets);
            if (next.states == reached.states && next.inputs == reached.inputs &&
                next.targets == reached.targets) return reached;
            reached = next;
        }
    }

    void justify(const Vertices& sources)
    {
        // For each source, keep same-winner choices when the owner wins
        // and every outgoing edge when the owner loses.
        Root edges(sylvan_or(estimate.states, sylvan_not(estimate.inputs)));
        edges = sylvan_and(edges, universe.inputs);
        edges = sylvan_and(edges, sources.states);
        justification.states = sylvan_or(justification.states, edges);

        edges = sylvan_or(sylvan_not(estimate.inputs), estimate.targets);
        edges = sylvan_and(edges, game.trans);
        edges = sylvan_and(edges, sources.inputs);
        justification.inputs = sylvan_or(justification.inputs, edges);

        // Priority vertices have a single successor, so their source set
        // fully describes their outgoing justification edges.
        justification.targets = sylvan_or(justification.targets, sources.targets);
    }

    const SymGame& game;
    Root outputAndTarget;
    Root toTarget;
    std::vector<Root> priorities;
    std::vector<Root> lower;
    Root evenTargets;
    Vertices universe;
    Vertices estimate;
    Vertices justification;
};

} // namespace

bool SymFPJSolver::run()
{
    FPJ solver(game);
    const auto iterations = solver.solve();
    if (verbose) std::cerr << "symbolic FPJ required " << iterations << " iterations.\n";
    return solver.installStrategy(game);
}
