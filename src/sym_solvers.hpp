#ifndef KNOR_SYM_SOLVERS_HPP
#define KNOR_SYM_SOLVERS_HPP

#include <map>
#include <memory>
#include <string_view>

class SymGame;

class SymSolver {
public:
    SymSolver(SymGame& game, bool verbose) : game(game), verbose(verbose) {}
    virtual ~SymSolver() = default;

    // Return whether the initial state is winning for the controller.
    // On a win, install the strategy relation over state, input, and output.
    virtual bool run() = 0;

protected:
    SymGame& game;
    bool verbose;
};

class SymSolvers {
public:
    using Constructor = std::unique_ptr<SymSolver> (*)(SymGame&, bool verbose);

    struct Info {
        std::string_view description;
        Constructor construct;
    };

    static constexpr std::string_view defaultId = "fpi";

    static const std::map<std::string_view, Info>& entries();
    static std::unique_ptr<SymSolver> construct(std::string_view id, SymGame&, bool verbose);
};

#endif
