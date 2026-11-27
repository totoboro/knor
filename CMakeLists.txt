cmake_minimum_required(VERSION 3.14)

project(knor
    VERSION 1.0.0
    DESCRIPTION "Knor, a synthesis tool for HOA parity automata using BDDs"
    HOMEPAGE_URL "https://github.com/trolando/knor"
    LANGUAGES C CXX
)

add_subdirectory(libs)

find_package(Boost REQUIRED random)

set(KNOR_SYMBOLIC_SOURCES
    src/bddtools.cpp
    src/symgame.cpp
    src/sym_solvers.cpp
    src/sym_solvers/declarative.cpp
    src/sym_solvers/fpi.cpp
    src/sym_solvers/fpj.cpp
)

# Knor itself
add_executable(knor)
target_sources(knor
    PRIVATE
        src/aigcircuit.cpp
        src/aiger.c
        src/abcminimization.cpp
        src/aigencoder.cpp
        src/bisim.cpp
        src/complete.cpp
        src/config.cpp
        src/encodingsearch.cpp
        src/gameconstructor.cpp
        src/knor.cpp
        src/mealy.cpp
        src/paritize.cpp
        src/permissive.cpp
        src/runstats.cpp
        src/simplehoa.cpp
        ${KNOR_SYMBOLIC_SOURCES}
)
target_compile_features(knor PUBLIC c_std_11 cxx_std_17)
target_compile_options(knor PRIVATE -Wall -Wextra -fno-strict-aliasing -Wno-deprecated -Wno-unused-parameter)
target_link_libraries(knor PRIVATE oink::oink sylvan::sylvan libabc)
target_link_libraries(knor PRIVATE Boost::boost)
if(CMAKE_HOST_SYSTEM MATCHES Linux)
    target_link_libraries(knor PRIVATE "-static")
endif()
target_include_directories(knor PRIVATE src)

add_executable(compare_cycles src/compare_cycles.cpp)
target_compile_features(compare_cycles PRIVATE cxx_std_17)
target_compile_options(compare_cycles PRIVATE -Wall -Wextra)
target_include_directories(compare_cycles PRIVATE src)
target_link_libraries(compare_cycles PRIVATE oink::oink sylvan::sylvan)

# Independent checker of the controllers against the automata, for the tests
add_executable(aigcheck)
target_sources(aigcheck
    PRIVATE
        test/aigcheck.cpp
        src/aiger.c
        src/paritize.cpp
        src/simplehoa.cpp
)
target_compile_features(aigcheck PUBLIC c_std_11 cxx_std_17)
target_compile_options(aigcheck PRIVATE -Wall -Wextra -fno-strict-aliasing -Wno-deprecated -Wno-unused-parameter)
target_include_directories(aigcheck PRIVATE src)

# The search over the number of controller states of the minimiser, against an oracle
add_executable(statesearch)
target_sources(statesearch PRIVATE test/statesearch.cpp)
target_compile_features(statesearch PUBLIC cxx_std_17)
target_compile_options(statesearch PRIVATE -Wall -Wextra)
target_include_directories(statesearch PRIVATE src)
find_package(Threads REQUIRED)
target_link_libraries(aigcheck PRIVATE Threads::Threads)

# Tests (ctest / make test)
enable_testing()
add_executable(bench_sym_solvers
    test/bench/main.cpp
    test/bench/process.cpp
    test/bench/core.cpp
    test/bench/common/terminal.cpp
    test/bench/display.cpp
    test/bench/live.cpp
    test/bench/summary.cpp
    test/bench/table.cpp
)
target_compile_features(bench_sym_solvers PRIVATE cxx_std_17)
target_compile_options(bench_sym_solvers PRIVATE -Wall -Wextra)
target_include_directories(bench_sym_solvers PRIVATE src)
target_link_libraries(bench_sym_solvers PRIVATE Boost::boost)
add_dependencies(bench_sym_solvers knor)

add_executable(bench_stats test/bench_stats.cpp test/bench/core.cpp)
target_compile_features(bench_stats PRIVATE cxx_std_17)
add_test(NAME benchmark_statistics COMMAND bench_stats)
add_test(NAME verdict_regression
    COMMAND bash ${CMAKE_SOURCE_DIR}/test/verdict_regression.sh $<TARGET_FILE:knor>)
add_test(NAME parser
    COMMAND bash ${CMAKE_SOURCE_DIR}/test/parser.sh $<TARGET_FILE:knor>)
add_test(NAME acceptance
    COMMAND bash ${CMAKE_SOURCE_DIR}/test/acceptance.sh $<TARGET_FILE:knor>)
add_test(NAME controllers
    COMMAND bash ${CMAKE_SOURCE_DIR}/test/controllers.sh $<TARGET_FILE:knor> $<TARGET_FILE:aigcheck>)
add_test(NAME aigcheck
    COMMAND bash ${CMAKE_SOURCE_DIR}/test/aigcheck.sh $<TARGET_FILE:knor> $<TARGET_FILE:aigcheck>)
add_test(NAME statesearch COMMAND statesearch)
add_executable(sym_solver_selection test/sym_solver_selection.cpp src/config.cpp)
target_compile_features(sym_solver_selection PRIVATE cxx_std_17)
target_include_directories(sym_solver_selection PRIVATE src)
target_link_libraries(sym_solver_selection PRIVATE oink::oink sylvan::sylvan)
add_executable(declarative_test test/declarative.cpp ${KNOR_SYMBOLIC_SOURCES})
target_compile_features(declarative_test PRIVATE cxx_std_17)
target_include_directories(declarative_test PRIVATE src)
target_link_libraries(declarative_test PRIVATE oink::oink sylvan::sylvan)
add_test(NAME declarative_multistrategies COMMAND declarative_test)
add_test(NAME cycle_comparison COMMAND bash ${CMAKE_SOURCE_DIR}/test/compare_cycles.sh $<TARGET_FILE:compare_cycles>)
add_test(NAME symbolic_solvers
    COMMAND bash ${CMAKE_SOURCE_DIR}/scripts/test_sym_solvers.sh
            --knor $<TARGET_FILE:knor> --aigcheck $<TARGET_FILE:aigcheck>
            --selection $<TARGET_FILE:sym_solver_selection>)
add_executable(bench_pty test/bench/test_pty.cpp test/bench/common/terminal.cpp)
target_compile_features(bench_pty PRIVATE cxx_std_17)
add_test(NAME symbolic_benchmarks
    COMMAND bash ${CMAKE_SOURCE_DIR}/test/bench/smoke.sh $<TARGET_FILE:bench_sym_solvers>
            $<TARGET_FILE:knor> ${CMAKE_SOURCE_DIR}/test/acceptance $<TARGET_FILE:bench_pty>)
set_tests_properties(symbolic_benchmarks PROPERTIES TIMEOUT 90)

find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME fingerprints
        COMMAND bash ${CMAKE_SOURCE_DIR}/test/fingerprints.sh $<TARGET_FILE:knor>)
else()
    message(STATUS "Python 3 not found: fingerprints are skipped")
endif()

# Optional: check the controllers and aigcheck itself with Spot, which shares no code with knor
find_program(AUTFILT autfilt)
find_package(Python3 COMPONENTS Interpreter)
if(AUTFILT AND Python3_Interpreter_FOUND)
    add_test(NAME spot_crosscheck
        COMMAND bash ${CMAKE_SOURCE_DIR}/test/spot_crosscheck.sh $<TARGET_FILE:knor> $<TARGET_FILE:aigcheck>
                ${AUTFILT} ${Python3_EXECUTABLE})
else()
    message(STATUS "autfilt (Spot) or Python 3 not found: the test spot_crosscheck is skipped (set AUTFILT to enable it)")
endif()
