#ifndef KNOR_SYM_FPJ_HPP
#define KNOR_SYM_FPJ_HPP

#include "sym_solvers.hpp"

class SymFPJSolver final : public SymSolver {
public:
    using SymSolver::SymSolver;
    bool run() override;
};

#endif
