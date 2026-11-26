/**
 * Copyright (c) 2020-2021 Tom van Dijk
 */

#include "fpi.hpp"

#include <cassert>
#include <iostream>

#include "bddtools.hpp"
#include "symgame.hpp"

using namespace sylvan;

bool SymFPISolver::run()
{
    // prepare Odd (all odd-priority states)

    auto odd = sylvan_ithvar(game.priobits-1); // deepest bit is the parity
    mtbdd_refs_pushptr(&odd);

    // prepare renamers s_to_ns and ns_to_s

    auto pns_to_ps = mtbdd_map_empty();
    auto ps_to_pns = mtbdd_map_empty();
    mtbdd_refs_pushptr(&pns_to_ps);
    mtbdd_refs_pushptr(&ps_to_pns);
    {
        auto _s = game.ps_vars;
        auto _n = game.pns_vars;
        while (!mtbdd_set_isempty(_s)) {
            auto sv = mtbdd_set_first(_s);
            auto nv = mtbdd_set_first(_n);
            _s = mtbdd_set_next(_s);
            _n = mtbdd_set_next(_n);
            pns_to_ps = mtbdd_map_add(pns_to_ps, nv, sylvan_ithvar(sv));
            ps_to_pns = mtbdd_map_add(ps_to_pns, sv, sylvan_ithvar(nv));
        }
        assert(mtbdd_set_isempty(_n));
    }

    // prepare for every priority, priostates := the states of that priority

    MTBDD priostates[game.maxprio+1];
    for (int i=0; i<=game.maxprio; i++) {
        priostates[i] = BDDTools::encode_prio(i, game.priobits);
        mtbdd_refs_pushptr(&priostates[i]);
    }

    // prepare for every priority, lowereq := the states of <= priority

    MTBDD lowereq[game.maxprio+1];
    for (int i=0; i<=game.maxprio; i++) {
        lowereq[i] = mtbdd_false;
        mtbdd_refs_pushptr(&lowereq[i]);
        for (int j=0; j<=i; j++) {
            lowereq[i] = sylvan_or(priostates[j], lowereq[i]);
        }
    }

    // using the freezing FPI algorithm
    // prepare the distractions set
    MTBDD distractions = mtbdd_false; // initially, no distractions
    mtbdd_refs_pushptr(&distractions);

    // prepare the strategies_bdd set
    MTBDD strategies_bdd = mtbdd_false; // will have strategies_bdd ([prio]state -> priostate)
    mtbdd_refs_pushptr(&strategies_bdd);

    // prepare for every priority, the set of frozen states
    MTBDD freeze[game.maxprio+1];
    for (int i=0; i<=game.maxprio; i++) {
        freeze[i] = mtbdd_false;
        mtbdd_refs_pushptr(&freeze[i]);
    }

    int pr = 0;
    int iterations = 0;
    while (pr <= game.maxprio) {
        ++iterations;

        MTBDD onestepeven = mtbdd_false;
        mtbdd_refs_pushptr(&onestepeven); // push onestepeven

        {
            // Compute OneStepEven := (Distraction /\ OddPrio) \/ ~(Distraction \/ OddPrio)
            MTBDD OddAndDistraction = sylvan_and(distractions, odd);
            mtbdd_refs_pushptr(&OddAndDistraction);

            MTBDD OddOrDistraction = sylvan_or(distractions, odd);
            mtbdd_refs_pushptr(&OddOrDistraction);

            onestepeven = sylvan_or(OddAndDistraction, sylvan_not(OddOrDistraction));
            mtbdd_refs_popptr(2); // pop OddAndDistraction, OddOrDistraction

            // and convert to prime variables
            onestepeven = sylvan_compose(onestepeven, ps_to_pns);
        }

        // then take product with transition
        // remember the strat: state -> uap -> cap
        MTBDD strat = onestepeven = sylvan_and_exists(game.trans, onestepeven, game.pns_vars);
        mtbdd_refs_pushptr(&strat);

        // Extract vertices won by even in one step = \forall U. \exists C. onestepeven
        onestepeven = sylvan_exists(onestepeven, game.cap_vars);
        onestepeven = sylvan_forall(onestepeven, game.uap_vars);

        // Restrict strat to states that are one step even (winning)
        strat = sylvan_and(strat, onestepeven);

        // those are won by Even in one step ...
        MTBDD newd = mtbdd_false;
        mtbdd_refs_pushptr(&newd); // push newd

        if ((pr&1) == 0) {
            // new EVEN distractions are states that are NOT one step even
            newd = sylvan_and(priostates[pr], sylvan_not(onestepeven));
        } else {
            // new ODD distractions are states that ARE one step even
            newd = sylvan_and(priostates[pr], onestepeven);
        }
        // remove vertices from newd that are already distractions
        newd = sylvan_and(newd, sylvan_not(distractions));

        if (newd != sylvan_false) {
            // add to distractions
            distractions = sylvan_or(distractions, newd);

            // now freeze/thaw/reset vertices <= pr
            MTBDD lwr = lowereq[pr];
            mtbdd_refs_pushptr(&lwr); // push lwr

            // remove vertices frozen at a higher priority
            for (int i=pr+1; i<=game.maxprio; i++) {
                // remove each higher freeze set from <lwr>
                lwr = sylvan_and(lwr, sylvan_not(freeze[i]));
            }

            // HANDLING THE STRATEGY
            //   strat := good_state -> uap -> cap
            // (only good/useful strategies_bdd) this way, we only store useful strategies_bdd
            // first restrict strat to <lwr> (<=pr and not frozen higher)
            strat = sylvan_and(strat, lwr);
            // next restrict strat to not frozen lower (so we preserve the correct strategy)
            for (int i=0; i<=pr; i++) {
                strat = sylvan_and(strat, sylvan_not(freeze[i]));
            }
            // now strat is only for unfrozen vertices in the <=pr game

            // Extract strategy (for controller) -- str_vars is all except priorities
            // strat = sylvan_project(strat, str_vars);
            MTBDD states_in_strat = sylvan_project(strat, game.ps_vars);
            mtbdd_refs_pushptr(&states_in_strat);
            strategies_bdd = sylvan_ite(states_in_strat, strat, strategies_bdd); // big updater...
            mtbdd_refs_popptr(1); // pop states_in_strat

            // NOW: freeze!
            // same parity, also distraction = freeze
            if (pr&1) {
                // pr is odd, so freeze stuff won by even
                // keep lower odd distractions
                MTBDD oddlwr = sylvan_and(lwr, odd);
                mtbdd_refs_pushptr(&oddlwr);
                oddlwr = sylvan_and(oddlwr, distractions);
                // keep lower even nondistractions
                MTBDD evenlwr = sylvan_and(lwr, sylvan_not(odd));
                mtbdd_refs_pushptr(&evenlwr);
                evenlwr = sylvan_and(evenlwr, sylvan_not(distractions));
                // take union as new freeze set
                freeze[pr] = sylvan_or(oddlwr, evenlwr);
                mtbdd_refs_popptr(2); // pop oddlwr, evenlwr
            } else {
                // pr is even, so freeze stuff won by odd
                // keep lower odd nondistractions
                MTBDD oddlwr = sylvan_and(lwr, odd);
                mtbdd_refs_pushptr(&oddlwr);
                oddlwr = sylvan_and(oddlwr, sylvan_not(distractions));
                // keep lower even distractions
                MTBDD evenlwr = sylvan_and(lwr, sylvan_not(odd));
                mtbdd_refs_pushptr(&evenlwr);
                evenlwr = sylvan_and(evenlwr, distractions);
                // take union as new freeze set
                freeze[pr] = sylvan_or(oddlwr, evenlwr);
                mtbdd_refs_popptr(2); // pop oddlwr, evenlwr
            }

            // select all lower not frozen at pr and reset them
            lwr = sylvan_and(lwr, sylvan_not(freeze[pr]));
            distractions = sylvan_and(distractions, sylvan_not(lwr));
            mtbdd_refs_popptr(1); // pop lwr

            // erase all lower freeze sets
            for (int i=0; i<pr; i++) freeze[i] = mtbdd_false;

            // finally reset pr to 0
            pr = 0;
        } else {
            // No distractions, so just update the strategy

            // Reduce strategy to <=pr game
            strat = sylvan_and(strat, lowereq[pr]);
            // Remove all frozen vertices from strat
            for (int i=0; i<=game.maxprio; i++) {
                strat = sylvan_and(strat, sylvan_not(freeze[i]));
            }
            // Now strat is only for unfrozen vertices in the <=pr game
            // Update <strategies_bdd> with <strat> but only for states in <strat>
            MTBDD states_in_strat = sylvan_project(strat, game.ps_vars);
            mtbdd_refs_pushptr(&states_in_strat);
            strategies_bdd = sylvan_ite(states_in_strat, strat, strategies_bdd); // big updater...
            mtbdd_refs_popptr(1); // pop states_in_strat

            pr++;
        }

        mtbdd_refs_popptr(3); // pop newd, strat, onestepeven
    }

    if (verbose) {
        std::cerr << "symbolic solver required " << iterations << " iterations." << std::endl;
    }

    // we now know if the initial state is distracting or not
    // We force initial state to be state 0 in construction
    auto initial = BDDTools::encode_priostate(0, 0, game.s_vars, game.p_vars);
    mtbdd_refs_pushptr(&initial);

    // Six individual roots and three arrays with one root per priority.
    const auto refs = 6 + 3 * (game.maxprio + 1);
    if (sylvan_and(initial, distractions) != sylvan_false) {
        mtbdd_refs_popptr(refs);
        return false;
    }

    // We only care about priority 0 priostates
    while (!mtbdd_isleaf(strategies_bdd) && mtbdd_getvar(strategies_bdd) < (unsigned) game.priobits) {
        strategies_bdd = mtbdd_getlow(strategies_bdd);
    }

    game.strategies = strategies_bdd;
    mtbdd_refs_popptr(refs);
    return true;
}
