#include <iostream>

#include "sym_solvers/declarative.hpp"
#include "symgame.hpp"

using namespace sylvan;

namespace {

bool checkEven()
{
    // Each state has an even self-loop and an odd edge to the other state.
    // Either cross edge can be selected, but together they make a bad cycle.
    SymGame game(1, 1, 0, 1, 1);
    const BddRoot state(sylvan_ithvar(1)), output(sylvan_ithvar(2));
    const BddRoot priority(sylvan_ithvar(3)), next(sylvan_ithvar(4));
    const BddRoot cross(sylvan_xor(state, next));
    const BddRoot stay_label(sylvan_and(sylvan_not(output), sylvan_not(priority)));
    const BddRoot cross_label(sylvan_and(output, priority));
    const BddRoot stay_trans(sylvan_and(stay_label, sylvan_not(cross)));
    const BddRoot cross_trans(sylvan_and(cross_label, cross));
    game.trans = sylvan_or(stay_trans, cross_trans);
    const auto result = SymDeclarativeSolver(game, false).solve();
    const BddRoot cross_choices(sylvan_and(result.strategy_choices[0], output));
    const BddRoot actions(mtbdd_set_addall(game.s_vars, game.cap_vars));
    const BddRoot cross_zero(sylvan_and_exists(cross_choices, sylvan_not(state), actions));
    const BddRoot cross_one(sylvan_and_exists(cross_choices, state, actions));
    const BddRoot cross_both(sylvan_and(cross_zero, cross_one));
    const BddRoot selected(sylvan_and(result.strategies[0], output));
    const BddRoot stay(sylvan_and(result.strategies[0], sylvan_not(output)));
    return result.winning_states[0] == sylvan_true
        && result.winning_states[1] == sylvan_false
        && sylvan_satcount(result.family, result.parameters) == 5
        && sylvan_and(result.family, cross_zero) != sylvan_false
        && sylvan_and(result.family, cross_one) != sylvan_false
        && sylvan_and(result.family, cross_both) == sylvan_false
        && (selected == sylvan_and(state, output) || selected == sylvan_and(sylvan_not(state), output))
        && sylvan_satcount(stay, actions) == 2;
}

bool checkOdd()
{
    // Odd can win by choosing input 1 forever. Input 0 alone loses and
    // admitting both inputs would allow an even self-loop forever.
    SymGame game(1, 1, 1, 0, 1);
    const BddRoot state(sylvan_ithvar(1)), input(sylvan_ithvar(2));
    const BddRoot priority(sylvan_ithvar(3)), next(sylvan_ithvar(4));
    const BddRoot loop(sylvan_and(sylvan_not(state), sylvan_not(next)));
    const BddRoot label(sylvan_xor(input, priority));
    game.trans = sylvan_and(loop, sylvan_not(label));
    const auto result = SymDeclarativeSolver(game, false).solve();
    return result.winning_states[0] == sylvan_false
        && result.winning_states[1] == sylvan_not(state)
        && sylvan_satcount(result.family, result.parameters) == 1
        && result.strategies[0] == sylvan_false
        && result.strategies[1] == sylvan_and(sylvan_not(state), input);
}

} // namespace

TASK_0(int, checkDeclarative)
{
    sylvan_set_limits(64LL << 20, 1, 4);
    sylvan_init_package();
    sylvan_init_mtbdd();
    const auto even = checkEven();
    const auto odd = checkOdd();
    sylvan_quit();
    if (!even || !odd) {
        std::cerr << "Unexpected declarative strategy family: Even check " << even
                  << ", Odd check " << odd << '\n';
        return 1;
    }
    return 0;
}

int main()
{
    lace_start(1, 1024 * 1024);
    const auto result = RUN(checkDeclarative);
    lace_stop();
    return result;
}
