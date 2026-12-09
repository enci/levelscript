add_executable(ls_tests
    test_lexer.cpp
    test_parser.cpp
    test_sema.cpp
    test_api.cpp
    test_inspect.cpp
    test_sequence.cpp
    test_modules.cpp
    test_graph.cpp
    test_graph_rules.cpp
    test_coverage.cpp
    test_partition.cpp
    test_directives.cpp
    test_masks.cpp
    test_graph_reads.cpp
    test_parameters.cpp
    test_place.cpp
    test_reset.cpp
)

target_link_libraries(ls_tests PRIVATE ls_lib Catch2::Catch2WithMain)
target_compile_definitions(ls_tests PRIVATE LS_AST_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/ast"
                                           LS_PROGRAMS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden/programs")
if(MSVC)
    target_compile_options(ls_tests PRIVATE /W4)
else()
    target_compile_options(ls_tests PRIVATE -Wall -Wextra)
endif()

include(CTest)
include(Catch)
catch_discover_tests(ls_tests)
