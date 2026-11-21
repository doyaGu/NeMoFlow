get_target_property(core_links nemoflow_core LINK_LIBRARIES)
get_target_property(core_object_links nemoflow_core_objects LINK_LIBRARIES)
if(core_object_links OR (core_links AND NOT core_links STREQUAL "m"))
    message(FATAL_ERROR "NeMoFlow core must link independently of host libraries")
endif()

add_executable(test_nemoflow_core core_test.c)
target_link_libraries(test_nemoflow_core PRIVATE nemoflow::core)
target_compile_features(test_nemoflow_core PRIVATE c_std_17)
foreach(suite IN ITEMS syntax expansion types effects conflicts)
    add_test(NAME nemoflow_core_${suite} COMMAND test_nemoflow_core ${suite})
endforeach()

# What is asked of a syntax tree before it is elaborated.
add_executable(test_nemoflow_syntax syntax_test.c)
target_link_libraries(test_nemoflow_syntax PRIVATE nemoflow::core)
target_compile_features(test_nemoflow_syntax PRIVATE c_std_17)
foreach(suite IN ITEMS expressions values features search)
    add_test(NAME nemoflow_core_tree_${suite} COMMAND test_nemoflow_syntax ${suite})
endforeach()

# Observations of every corpus source are compared with its golden: its
# parse, canonical text, analysis, expansion, reference run and native graph.
# tests/corpus and the scenario sources are tracked; an optional corpus/ at the
# repository root holds local sources, such as Level 0 exports of files that
# cannot be distributed.
add_executable(test_nemoflow_corpus corpus_test.c)
target_link_libraries(test_nemoflow_corpus PRIVATE nemoflow::core)
target_include_directories(test_nemoflow_corpus PRIVATE "${NEMOFLOW_YYJSON_DIR}/src")
target_compile_features(test_nemoflow_corpus PRIVATE c_std_17)
foreach(corpus IN ITEMS tracked local)
    if(corpus STREQUAL "tracked")
        set(corpus_root "${CMAKE_CURRENT_SOURCE_DIR}/corpus")
    else()
        set(corpus_root "${NEMOFLOW_SOURCE_ROOT}/corpus")
    endif()
    file(GLOB corpus_sources CONFIGURE_DEPENDS "${corpus_root}/*.nmf")
    if(corpus STREQUAL "tracked")
        file(GLOB scenario_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/scenarios/*.nmf")
        list(APPEND corpus_sources ${scenario_sources})
    endif()
    if(corpus_sources)
        list(SORT corpus_sources)
        list(JOIN corpus_sources "\n" corpus_lines)
        file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/corpus-${corpus}.list" "${corpus_lines}\n")
        add_test(NAME nemoflow_core_corpus_${corpus}
            COMMAND test_nemoflow_corpus check "${CMAKE_CURRENT_BINARY_DIR}/corpus-${corpus}.list")
    endif()
endforeach()

# The reference interpreter runs each scenario; hand-written expectations must
# hold and the recorded trace must not change.
add_executable(test_nemoflow_scenarios scenario_test.c)
target_link_libraries(test_nemoflow_scenarios PRIVATE nemoflow::core)
target_include_directories(test_nemoflow_scenarios PRIVATE "${NEMOFLOW_YYJSON_DIR}/src")
target_compile_features(test_nemoflow_scenarios PRIVATE c_std_17)
file(GLOB scenario_files CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/scenarios/*.scn")
list(SORT scenario_files)
list(JOIN scenario_files "\n" scenario_lines)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/scenarios.list" "${scenario_lines}\n")
add_test(NAME nemoflow_core_scenarios
    COMMAND test_nemoflow_scenarios check "${CMAKE_CURRENT_BINARY_DIR}/scenarios.list")

add_test(NAME nemoflow_core_dependency_audit
    COMMAND "${CMAKE_COMMAND}"
        "-DCORE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}/.."
        "-DYYJSON_ROOT=${NEMOFLOW_YYJSON_DIR}/src"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/verify_dependencies.cmake"
)

get_target_property(workflow_links nemoflow_workflow LINK_LIBRARIES)
if(NOT workflow_links STREQUAL "nemoflow::core")
    message(FATAL_ERROR "NeMoFlow workflow must link independently of host libraries")
endif()
add_executable(test_nemoflow_workflow workflow_test.c)
target_link_libraries(test_nemoflow_workflow PRIVATE nemoflow::workflow)
add_test(NAME nemoflow_workflow_document_port COMMAND test_nemoflow_workflow)

if(TARGET nemoflow_libnmo)
    add_executable(test_nemoflow_save_layout save_layout_test.c)
    target_link_libraries(test_nemoflow_save_layout PRIVATE nemoflow::libnmo)
    target_include_directories(test_nemoflow_save_layout PRIVATE "${NEMOFLOW_YYJSON_DIR}/src")
    target_compile_features(test_nemoflow_save_layout PRIVATE c_std_17)
    add_test(NAME nemoflow_file_save_layout
        COMMAND test_nemoflow_save_layout "${CMAKE_CURRENT_BINARY_DIR}/save-layout.nms")
endif()

# Scenarios that native graphs can express are compiled, run in the libnmo
# engine and compared with the reference interpreter.
if(TARGET nemoflow_libnmo AND TARGET nmo::bb_virtools)
    add_executable(test_nemoflow_engine engine_test.c)
    target_link_libraries(test_nemoflow_engine PRIVATE nemoflow::libnmo nmo::bb_virtools)
    target_include_directories(test_nemoflow_engine PRIVATE "${NEMOFLOW_YYJSON_DIR}/src")
    target_compile_features(test_nemoflow_engine PRIVATE c_std_17)
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/engine")
    add_test(NAME nemoflow_file_engine
        COMMAND test_nemoflow_engine "${libnmo_DATA_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/engine"
            "${CMAKE_CURRENT_BINARY_DIR}/scenarios.list"
            "${CMAKE_CURRENT_SOURCE_DIR}/scenarios/engine.required")
    # The same comparison for every behavior of the corpus, each driven by a
    # scenario the test makes up. A second seed gives each another one.
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/engine-corpus")
    foreach(seed IN ITEMS first second)
        add_test(NAME nemoflow_file_engine_corpus_${seed}
            COMMAND test_nemoflow_engine "${libnmo_DATA_DIR}"
                "${CMAKE_CURRENT_BINARY_DIR}/engine-corpus"
                "${CMAKE_CURRENT_BINARY_DIR}/corpus-tracked.list"
                "${CMAKE_CURRENT_SOURCE_DIR}/corpus/engine.required" ${seed})
    endforeach()
    # Both write the harness of a source under the source's name.
    set_tests_properties(nemoflow_file_engine_corpus_first nemoflow_file_engine_corpus_second
        PROPERTIES RESOURCE_LOCK nemoflow_engine_corpus)
endif()

if(TARGET nemoflow_cli)
    add_test(NAME nemoflow_file_cli
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:nemoflow_cli>"
            "-DDATA_DIR=${libnmo_DATA_DIR}"
            "-DSOURCE=${NEMOFLOW_SOURCE_ROOT}/examples/merge.nmf"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/file-cli"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/file_cli.cmake")
    add_test(NAME nemoflow_file_integer_equality
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:nemoflow_cli>"
            "-DDATA_DIR=${libnmo_DATA_DIR}"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/integer-equality"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/integer_equality_cli.cmake")
    add_test(NAME nemoflow_file_regions
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:nemoflow_cli>"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/file-regions"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/file_regions.cmake")
endif()
