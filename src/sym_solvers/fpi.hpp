#ifndef KNOR_SYM_FPI_HPP
#define KNOR_SYM_FPI_HPP

#include "sym_solvers.hpp"

class SymFPISolver final : public SymSolver {
public:
    using SymSolver::SymSolver;
    bool run() override;
};

#endif
