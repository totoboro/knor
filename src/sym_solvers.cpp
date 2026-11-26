#include "sym_solvers.hpp"

#include <stdexcept>
#include <string>

#include "sym_solvers/fpi.hpp"

const std::map<std::string_view, SymSolvers::Info>& SymSolvers::entries()
{
    static const std::map<std::string_view, Info> solvers = {
        {"fpi", {"Freezing fixpoint iteration (DFI/FPI)",
                 [](SymGame& game, bool verbose) -> std::unique_ptr<SymSolver> {
                     return std::make_unique<SymFPISolver>(game, verbose);
                 }}},
    };
    return solvers;
}

std::unique_ptr<SymSolver> SymSolvers::construct(std::string_view id, SymGame& game, bool verbose)
{
    const auto& solvers = entries();
    const auto it = solvers.find(id);
    if (it == solvers.end()) {
        throw std::invalid_argument("unknown symbolic solver: " + std::string(id));
    }
    return it->second.construct(game, verbose);
}
