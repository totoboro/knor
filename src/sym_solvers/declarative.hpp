#ifndef KNOR_SYM_SOLVERS_DECLARATIVE_HPP
#define KNOR_SYM_SOLVERS_DECLARATIVE_HPP

#include <array>

#include "bddtools.hpp"
#include "sym_solvers.hpp"

class SymDeclarativeSolver final : public SymSolver {
public:
    using SymSolver::SymSolver;

    struct Result {
        // Satisfying assignments encode all pairs of winning multistrategies.
        BddRoot family;
        BddRoot parameters{sylvan::mtbdd_set_empty()};
        std::array<BddRoot, 2> winning_states;
        // Even moves use state/input/output variables, Odd moves use state/input.
        // The parameterized relations can be restricted to any model of family.
        std::array<BddRoot, 2> strategy_choices;
        std::array<BddRoot, 2> strategies;
    };

    Result solve();
    bool run() override;
};

#endif
