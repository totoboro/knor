#include <iostream>

#include "config.hpp"
#include "sym_solvers.hpp"

// Exercise the production parser with more than one registered ID.
const std::map<std::string_view, SymSolvers::Info>& SymSolvers::entries()
{
    static const std::map<std::string_view, Info> solvers = {
        {"fpi", {"FPI test entry", nullptr}},
        {"other", {"Second test entry", nullptr}},
    };
    return solvers;
}

int main(int argc, char** argv)
{
    const auto config = Config::parse(argc, argv);
    std::cout << config.symbolicSolver << '\n';
}
