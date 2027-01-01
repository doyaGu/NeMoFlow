get_target_property(core_links nmf_core LINK_LIBRARIES)
get_target_property(core_object_links nmf_core_objects LINK_LIBRARIES)
if(core_object_links OR (core_links AND NOT core_links STREQUAL "m"))
    message(FATAL_ERROR "NeMoFlow core must link independently of host libraries")
endif()
get_target_property(runtime_links nmf_runtime LINK_LIBRARIES)
if(NOT runtime_links STREQUAL "nmf::core")
    message(FATAL_ERROR "NeMoFlow runtime must link independently of host libraries")
endif()

# Where the tests read the libraries generated from the original.
add_compile_definitions(NMF_TEST_LIBRARY_DIR="${NMF_LIBRARY_DIR}")

if(TARGET nmf::ck2)
    add_executable(test_nmf_ck2_catalog ck2_catalog_test.cpp)
    target_link_libraries(test_nmf_ck2_catalog PRIVATE nmf::ck2 CK2)
    target_compile_features(test_nmf_ck2_catalog PRIVATE cxx_std_17)
    add_test(NAME nmf_ck2_catalog COMMAND test_nmf_ck2_catalog)

    add_executable(test_nmf_ck2_host ck2_host_test.cpp)
    target_link_libraries(test_nmf_ck2_host PRIVATE nmf::ck2 nmf::build CK2)
    target_compile_features(test_nmf_ck2_host PRIVATE cxx_std_17)
    add_test(NAME nmf_ck2_host COMMAND test_nmf_ck2_host "${NMF_LIBRARY_DIR}")
endif()

add_executable(test_nmf_core core_test.c)
target_link_libraries(test_nmf_core PRIVATE nmf::core)
target_compile_features(test_nmf_core PRIVATE c_std_17)
foreach(suite IN ITEMS syntax expansion placement types effects conflicts order timers batch operations)
    add_test(NAME nmf_core_${suite} COMMAND test_nmf_core ${suite})
endforeach()

add_executable(test_nmf_static_facts static_facts_test.c)
target_link_libraries(test_nmf_static_facts PRIVATE nmf::core)
target_compile_features(test_nmf_static_facts PRIVATE c_std_17)
add_test(NAME nmf_semantics_facts COMMAND test_nmf_static_facts)

add_executable(test_nmf_semantics semantics_test.c)
target_link_libraries(test_nmf_semantics PRIVATE nmf::core)
target_compile_features(test_nmf_semantics PRIVATE c_std_17)
foreach(suite IN ITEMS standalone managed anchored)
    add_test(NAME nmf_semantics_${suite} COMMAND test_nmf_semantics ${suite})
endforeach()
add_test(NAME nmf_semantics_corpus COMMAND "${CMAKE_COMMAND}"
    "-DSEMANTICS=$<TARGET_FILE:test_nmf_semantics>"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/semantic_corpus.cmake")

# What is asked of a syntax tree before it is elaborated.
add_executable(test_nmf_syntax syntax_test.c)
target_link_libraries(test_nmf_syntax PRIVATE nmf::core)
target_compile_features(test_nmf_syntax PRIVATE c_std_17)
foreach(suite IN ITEMS expressions values features search diagnostics locale format owners objects)
    add_test(NAME nmf_core_tree_${suite} COMMAND test_nmf_syntax ${suite})
endforeach()

# The build layer against a host that exists only in the test.
add_executable(test_nmf_build build_test.c)
target_link_libraries(test_nmf_build PRIVATE nmf::build)
target_compile_features(test_nmf_build PRIVATE c_std_17)
foreach(suite IN ITEMS prototypes values)
    add_test(NAME nmf_build_${suite} COMMAND test_nmf_build ${suite})
endforeach()
add_executable(test_nmf_structure structure_test.c)
target_link_libraries(test_nmf_structure PRIVATE nmf::build)
target_compile_features(test_nmf_structure PRIVATE c_std_17)
foreach(suite IN ITEMS roles refusals behaviors regions scale script catalog operations)
    add_test(NAME nmf_build_structure_${suite} COMMAND test_nmf_structure ${suite})
endforeach()
# The same structures when the host's catalog is the program that declares
# its blocks as extern blocks.
foreach(suite IN ITEMS roles refusals behaviors regions scale script operations)
    add_test(NAME nmf_build_structure_${suite}_declared
        COMMAND test_nmf_structure ${suite} declared)
endforeach()

# Observations of every corpus source are compared with its golden: its
# parse, canonical text, analysis, expansion, reference run, native graph and
# what a host is asked to build for it.
# tests/corpus and the scenario sources are tracked; an optional corpus/ at the
# repository root holds local sources, such as Level 0 exports of files that
# cannot be distributed.
add_executable(test_nmf_corpus corpus_test.c)
target_link_libraries(test_nmf_corpus PRIVATE nmf::build)
target_include_directories(test_nmf_corpus PRIVATE "${NMF_YYJSON_DIR}/src")
target_compile_features(test_nmf_corpus PRIVATE c_std_17)
add_test(NAME nmf_core_dump_bound_handler
    COMMAND test_nmf_corpus dump "${CMAKE_CURRENT_SOURCE_DIR}/bound_handler.nmf")
set_tests_properties(nmf_core_dump_bound_handler PROPERTIES
    PASS_REGULAR_EXPRESSION "script Compute [{]"
    FAIL_REGULAR_EXPRESSION "stable=0;faithful=0")
foreach(suite IN ITEMS standalone managed anchored expressions versions diagnostics)
    add_test(NAME nmf_grammar_${suite} COMMAND test_nmf_corpus grammar ${suite})
endforeach()
foreach(corpus IN ITEMS tracked local)
    if(corpus STREQUAL "tracked")
        set(corpus_root "${CMAKE_CURRENT_SOURCE_DIR}/corpus")
    else()
        set(corpus_root "${NMF_SOURCE_ROOT}/corpus")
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
        add_test(NAME nmf_core_corpus_${corpus}
            COMMAND test_nmf_corpus check "${CMAKE_CURRENT_BINARY_DIR}/corpus-${corpus}.list")
        if(corpus STREQUAL "tracked")
            file(GLOB extras CONFIGURE_DEPENDS "${NMF_SOURCE_ROOT}/examples/*.nmf"
                "${NMF_SOURCE_ROOT}/examples/host-cpp/*.nmf" "${NMF_SOURCE_ROOT}/library/*.nmf"
                "${CMAKE_CURRENT_SOURCE_DIR}/*.nmf" "${CMAKE_CURRENT_SOURCE_DIR}/messages/*.nmf")
            list(JOIN extras "\n" extension_lines)
            file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/extensions.list" "${corpus_lines}\n${extension_lines}\n")
            add_test(NAME nmf_semantics_extensions
                COMMAND test_nmf_semantics extensions "${CMAKE_CURRENT_BINARY_DIR}/extensions.list")
            add_test(NAME nmf_core_corpus_${corpus}_declared
                COMMAND test_nmf_corpus check "${CMAKE_CURRENT_BINARY_DIR}/corpus-${corpus}.list"
                        declared)
        endif()
    endif()
endforeach()

# The reference interpreter runs each scenario; hand-written expectations must
# hold and the recorded trace must not change.
add_executable(test_nmf_scenarios scenario_test.c)
target_link_libraries(test_nmf_scenarios PRIVATE nmf::core)
target_include_directories(test_nmf_scenarios PRIVATE "${NMF_YYJSON_DIR}/src")
target_compile_features(test_nmf_scenarios PRIVATE c_std_17)
file(GLOB scenario_files CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/scenarios/*.scn")
list(SORT scenario_files)
list(JOIN scenario_files "\n" scenario_lines)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/scenarios.list" "${scenario_lines}\n")
add_test(NAME nmf_core_scenarios
    COMMAND test_nmf_scenarios check "${CMAKE_CURRENT_BINARY_DIR}/scenarios.list")

add_test(NAME nmf_core_dependency_audit
    COMMAND "${CMAKE_COMMAND}"
        "-DCORE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}/.."
        "-DYYJSON_ROOT=${NMF_YYJSON_DIR}/src"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/verify_dependencies.cmake"
)
add_test(NAME nmf_adapter_include_audit
    COMMAND "${CMAKE_COMMAND}" "-DCORE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}/.."
        -P "${CMAKE_CURRENT_SOURCE_DIR}/verify_adapter_includes.cmake"
)

add_test(NAME nmf_cli_thin_audit
    COMMAND "${CMAKE_COMMAND}"
        "-DCLI_ROOT=${CMAKE_CURRENT_SOURCE_DIR}/../cli"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/verify_cli_thin.cmake"
)

# The core as an embedder sees it, through its public header alone.
add_executable(test_nmf_public public_test.c)
target_link_libraries(test_nmf_public PRIVATE nmf::core)
target_compile_features(test_nmf_public PRIVATE c_std_17)
add_test(NAME nmf_core_public COMMAND test_nmf_public)

add_executable(test_nmf_stamp stamp_test.c)
target_link_libraries(test_nmf_stamp PRIVATE nmf::core)
target_compile_features(test_nmf_stamp PRIVATE c_std_17)
add_test(NAME nmf_core_stamp COMMAND test_nmf_stamp)

find_package(Python3 3.9 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    find_program(NMF_LEAN lean DOC "Lean 4.19.0 for the synchronous core proofs")
    if(NMF_LEAN)
        add_test(NAME nmf_kernel_proofs COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/test_kernel.py" --lean "${NMF_LEAN}")
    else()
        message(STATUS "S4 proof tests disabled. Set NMF_LEAN to Lean 4.19.0 to enable them.")
    endif()
    add_test(NAME nmf_evidence
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/test_evidence.py")
endif()

add_executable(test_nmf_effects effects_test.c)
target_link_libraries(test_nmf_effects PRIVATE nmf::runtime)
target_compile_features(test_nmf_effects PRIVATE c_std_17)
add_test(NAME nmf_effects COMMAND test_nmf_effects)

add_executable(test_nmf_temporal temporal_test.c)
target_link_libraries(test_nmf_temporal PRIVATE nmf::runtime)
target_compile_features(test_nmf_temporal PRIVATE c_std_17)
add_test(NAME nmf_temporal COMMAND test_nmf_temporal)

add_executable(test_nmf_events events_test.c)
target_link_libraries(test_nmf_events PRIVATE nmf::runtime)
target_compile_features(test_nmf_events PRIVATE c_std_17)
add_test(NAME nmf_events COMMAND test_nmf_events)

add_executable(test_nmf_runtime runtime_test.c)
target_link_libraries(test_nmf_runtime PRIVATE nmf::runtime nmf::build)
target_compile_features(test_nmf_runtime PRIVATE c_std_17)
add_test(NAME nmf_runtime COMMAND test_nmf_runtime)

# Each public header compiles by itself, as C and, given a compiler for it,
# as C++, with every warning an error.
set(nmf_public_headers common syntax behavior block steps interpreter effects semantics native core host build runtime
    workflow files library export region schedule)
if(TARGET nmf::units)
    list(APPEND nmf_public_headers unit)
endif()
include(CheckLanguage)
check_language(CXX)
if(CMAKE_CXX_COMPILER)
    enable_language(CXX)
endif()
set(header_sources "")
foreach(header IN LISTS nmf_public_headers)
    set(source "${CMAKE_CURRENT_BINARY_DIR}/headers/${header}.c")
    file(WRITE "${source}" "#include <nmf/${header}.h>\nint nmf_header_${header};\n")
    list(APPEND header_sources "${source}")
    if(CMAKE_CXX_COMPILER)
        set(source "${CMAKE_CURRENT_BINARY_DIR}/headers/${header}.cpp")
        file(WRITE "${source}" "#include <nmf/${header}.h>\nint nmf_header_${header}_cpp;\n")
        list(APPEND header_sources "${source}")
    endif()
endforeach()
add_library(test_nmf_headers OBJECT ${header_sources})
target_link_libraries(test_nmf_headers PRIVATE nmf::build nmf::runtime nmf::workflow)
set_target_properties(test_nmf_headers PROPERTIES C_STANDARD 17 C_EXTENSIONS OFF
                                                   CXX_STANDARD 17 CXX_EXTENSIONS OFF)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_nmf_headers PRIVATE -Wall -Wextra -pedantic -Werror)
endif()

# The examples, each built with NeMoFlow as a part of its own project.
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    set(example_flags "-Wall -Wextra -Werror")
else()
    set(example_flags "")
endif()
add_test(NAME nmf_example_c
    COMMAND "${CMAKE_CTEST_COMMAND}"
        --build-and-test "${NMF_SOURCE_ROOT}/examples/check-source"
            "${CMAKE_CURRENT_BINARY_DIR}/example-c"
        --build-generator "${CMAKE_GENERATOR}"
        --build-options "-DNMF_SOURCE_DIR=${NMF_SOURCE_ROOT}"
            "-DCMAKE_C_COMPILER_LAUNCHER=${CMAKE_C_COMPILER_LAUNCHER}"
            "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}" "-DCMAKE_C_FLAGS=${example_flags}"
        --test-command check-source "${NMF_SOURCE_ROOT}/examples/merge.nmf" "${NMF_LIBRARY_DIR}")
if(CMAKE_CXX_COMPILER)
    add_test(NAME nmf_example_cpp
        COMMAND "${CMAKE_CTEST_COMMAND}"
            --build-and-test "${NMF_SOURCE_ROOT}/examples/host-cpp"
                "${CMAKE_CURRENT_BINARY_DIR}/example-cpp"
            --build-generator "${CMAKE_GENERATOR}"
            --build-options "-DNMF_SOURCE_DIR=${NMF_SOURCE_ROOT}"
            "-DCMAKE_C_COMPILER_LAUNCHER=${CMAKE_C_COMPILER_LAUNCHER}"
                "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}"
                "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}" "-DCMAKE_CXX_COMPILER_LAUNCHER=${CMAKE_CXX_COMPILER_LAUNCHER}"
                "-DCMAKE_CXX_FLAGS=${example_flags}"
            --test-command host-cpp "${NMF_LIBRARY_DIR}" "${NMF_SOURCE_ROOT}/examples/host-cpp/relay.nmf"
                "${NMF_SOURCE_ROOT}/examples/host-cpp/counter.nmf")
endif()

get_target_property(regions_links nmf_regions LINK_LIBRARIES)
if(NOT regions_links STREQUAL "nmf::core")
    message(FATAL_ERROR "NeMoFlow regions must link independently of host libraries")
endif()
get_target_property(files_links nmf_files LINK_LIBRARIES)
if(NOT files_links STREQUAL "nmf::regions")
    message(FATAL_ERROR "NeMoFlow files must link only nmf::regions")
endif()
get_target_property(workflow_links nmf_workflow INTERFACE_LINK_LIBRARIES)
if(NOT workflow_links STREQUAL "nmf::files")
    message(FATAL_ERROR "NeMoFlow workflow compatibility target must link only nmf::files")
endif()
add_executable(test_nmf_files files_test.c)
target_link_libraries(test_nmf_files PRIVATE nmf::files)
target_include_directories(test_nmf_files PRIVATE "${NMF_YYJSON_DIR}/src")
target_compile_features(test_nmf_files PRIVATE c_std_17)
add_test(NAME nmf_files COMMAND test_nmf_files)
add_executable(test_nmf_workflow workflow_test.c)
target_link_libraries(test_nmf_workflow PRIVATE nmf::workflow)
add_test(NAME nmf_workflow_document_port COMMAND test_nmf_workflow)
add_executable(test_nmf_pulse_decompile pulse_decompile_test.c)
target_link_libraries(test_nmf_pulse_decompile PRIVATE nmf::regions)
add_test(NAME nmf_decompile_pulse COMMAND test_nmf_pulse_decompile)
add_executable(test_nmf_region_schedule region_schedule_test.c)
target_link_libraries(test_nmf_region_schedule PRIVATE nmf::build nmf::regions)
add_test(NAME nmf_regions_schedule COMMAND test_nmf_region_schedule)
add_executable(test_nmf_view view_test.c)
target_link_libraries(test_nmf_view PRIVATE nmf::regions)
add_test(NAME nmf_decompile_view COMMAND test_nmf_view)
add_executable(test_nmf_region_control region_control_test.c)
target_link_libraries(test_nmf_region_control PRIVATE nmf::regions)
add_test(NAME nmf_regions_control COMMAND test_nmf_region_control)
add_executable(test_nmf_managed_verification managed_verification_test.c)
target_link_libraries(test_nmf_managed_verification PRIVATE nmf::regions)
add_test(NAME nmf_regions_managed_verification COMMAND test_nmf_managed_verification)
add_executable(test_nmf_region_fingerprint region_fingerprint_test.c)
target_link_libraries(test_nmf_region_fingerprint PRIVATE nmf::regions)
add_test(NAME nmf_regions_bridge_fingerprint COMMAND test_nmf_region_fingerprint)
add_executable(test_nmf_region_anchors region_anchors_test.c)
target_link_libraries(test_nmf_region_anchors PRIVATE nmf::regions)
add_test(NAME nmf_regions_anchors COMMAND test_nmf_region_anchors)
add_executable(test_nmf_region_link_references region_link_references_test.c)
target_link_libraries(test_nmf_region_link_references PRIVATE nmf::regions)
add_test(NAME nmf_regions_link_references COMMAND test_nmf_region_link_references)
add_executable(test_nmf_compare compare_test.c)
target_link_libraries(test_nmf_compare PRIVATE nmf::core)
add_test(NAME nmf_language_compare COMMAND test_nmf_compare)
add_executable(test_nmf_flow_prove flow_prove_test.c)
target_link_libraries(test_nmf_flow_prove PRIVATE nmf::regions)
add_test(NAME nmf_regions_flow_prove COMMAND test_nmf_flow_prove)
add_executable(test_nmf_region_layout_preflight region_layout_preflight_test.c)
target_link_libraries(test_nmf_region_layout_preflight PRIVATE nmf::regions)
add_test(NAME nmf_regions_layout_preflight COMMAND test_nmf_region_layout_preflight)
add_executable(test_nmf_region_plan region_plan_test.c)
target_link_libraries(test_nmf_region_plan PRIVATE nmf::regions)
add_test(NAME nmf_regions_bridge_plan COMMAND test_nmf_region_plan)
add_executable(test_nmf_region_bridge_apply region_bridge_apply_test.c)
target_link_libraries(test_nmf_region_bridge_apply PRIVATE nmf::regions)
add_test(NAME nmf_regions_bridge_apply COMMAND test_nmf_region_bridge_apply)

if(TARGET nmf_libnmo)
    add_executable(test_nmf_text_encoding text_encoding_test.c)
    target_include_directories(test_nmf_text_encoding PRIVATE "${NMF_SOURCE_ROOT}")
    target_link_libraries(test_nmf_text_encoding PRIVATE nmf::libnmo)
    target_compile_features(test_nmf_text_encoding PRIVATE c_std_17)
    add_test(NAME nmf_file_text_encoding COMMAND test_nmf_text_encoding)

    add_executable(test_nmf_helper_blocks helper_blocks_test.c)
    target_include_directories(test_nmf_helper_blocks PRIVATE "${NMF_SOURCE_ROOT}")
    target_link_libraries(test_nmf_helper_blocks PRIVATE nmf::libnmo)
    target_include_directories(test_nmf_helper_blocks PRIVATE "${NMF_YYJSON_DIR}/src")
    target_compile_features(test_nmf_helper_blocks PRIVATE c_std_17)
    add_test(NAME nmf_file_helper_blocks COMMAND test_nmf_helper_blocks "${libnmo_DATA_DIR}")

    add_executable(test_nmf_data_cycles data_cycles_test.c)
    target_include_directories(test_nmf_data_cycles PRIVATE "${NMF_SOURCE_ROOT}")
    target_link_libraries(test_nmf_data_cycles PRIVATE nmf::libnmo)
    target_include_directories(test_nmf_data_cycles PRIVATE "${NMF_YYJSON_DIR}/src")
    target_compile_features(test_nmf_data_cycles PRIVATE c_std_17)
    add_test(NAME nmf_file_data_cycles COMMAND test_nmf_data_cycles "${libnmo_DATA_DIR}")

    add_executable(test_nmf_save_layout save_layout_test.c)
    target_include_directories(test_nmf_save_layout PRIVATE "${NMF_SOURCE_ROOT}")
    target_link_libraries(test_nmf_save_layout PRIVATE nmf::libnmo)
    target_include_directories(test_nmf_save_layout PRIVATE "${NMF_YYJSON_DIR}/src")
    target_compile_features(test_nmf_save_layout PRIVATE c_std_17)
    add_test(NAME nmf_file_save_layout
        COMMAND test_nmf_save_layout "${CMAKE_CURRENT_BINARY_DIR}/save-layout.nms")

    add_executable(test_nmf_managed_scenarios managed_scenarios_test.c)
    target_link_libraries(test_nmf_managed_scenarios PRIVATE nmf::libnmo)
    target_compile_features(test_nmf_managed_scenarios PRIVATE c_std_17)
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/managed-scenarios")
    add_test(NAME nmf_file_managed_scenarios
        COMMAND test_nmf_managed_scenarios "${libnmo_DATA_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/scenarios.list"
        WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/managed-scenarios")

    set(message_list "${CMAKE_CURRENT_BINARY_DIR}/messages.list")
    file(WRITE "${message_list}" "")
    foreach(case IN ITEMS arrival ordered-waits shared-waits concurrent-targets mixed-batch module-waits order-data)
        file(APPEND "${message_list}" "${CMAKE_CURRENT_SOURCE_DIR}/messages/${case}.scn\n")
    endforeach()
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/managed-messages")
    add_test(NAME nmf_file_managed_messages
        COMMAND test_nmf_managed_scenarios "${libnmo_DATA_DIR}" "${message_list}"
        WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/managed-messages")

    add_executable(test_nmf_instance_oracle instance_oracle_test.c)
    target_include_directories(test_nmf_instance_oracle PRIVATE "${NMF_SOURCE_ROOT}")
    target_link_libraries(test_nmf_instance_oracle PRIVATE nmf::libnmo)
    target_include_directories(test_nmf_instance_oracle PRIVATE "${NMF_YYJSON_DIR}/src")
    target_compile_features(test_nmf_instance_oracle PRIVATE c_std_17)
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/instance-oracle")
    add_test(NAME nmf_file_instance_oracle
        COMMAND test_nmf_instance_oracle "${libnmo_DATA_DIR}" "${NMF_LIBRARY_DIR}"
        WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/instance-oracle")
endif()

# Scenarios that native graphs can express are compiled, run in the libnmo
# engine and compared with the reference interpreter.
if(TARGET nmf_libnmo_engine AND TARGET nmo::bb_virtools)
    include(libnmo_corpus.cmake)
    include(libnmo_structure.cmake)
    add_executable(test_nmf_engine engine_test.c libnmo_scenario.c engine_harness.c)
    target_include_directories(test_nmf_engine PRIVATE "${NMF_SOURCE_ROOT}")
    target_link_libraries(test_nmf_engine PRIVATE nmf::libnmo_engine nmo::bb_virtools)
    if(TARGET nmo::bb_terratools)
        target_link_libraries(test_nmf_engine PRIVATE nmo::bb_terratools)
        target_compile_definitions(test_nmf_engine PRIVATE NMF_TEST_TERRATOOLS)
        set(nmf_video_reference "--terratools")
    endif()
    target_include_directories(test_nmf_engine PRIVATE "${NMF_YYJSON_DIR}/src")
    target_compile_features(test_nmf_engine PRIVATE c_std_17)
    include(libnmo_controls.cmake)
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/engine")
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/dispatch")
    set(dispatch_cases ordered-dispatch timer-slots-cycle)
    set(dispatch_list "")
    foreach(stem IN LISTS dispatch_cases)
        string(APPEND dispatch_list "${CMAKE_CURRENT_SOURCE_DIR}/scenarios/${stem}.scn\n")
    endforeach()
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/dispatch/cases.list" "${dispatch_list}")
    list(JOIN dispatch_cases "\n" dispatch_required)
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/dispatch/required" "${dispatch_required}\n")
    add_test(NAME nmf_file_dispatch_engine
        COMMAND test_nmf_engine "${libnmo_DATA_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/dispatch"
            "${CMAKE_CURRENT_BINARY_DIR}/dispatch/cases.list"
            "${CMAKE_CURRENT_BINARY_DIR}/dispatch/required" --dispatch)
    add_test(NAME nmf_file_engine
        COMMAND test_nmf_engine "${libnmo_DATA_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/engine"
            "${CMAKE_CURRENT_BINARY_DIR}/scenarios.list"
            "${CMAKE_CURRENT_SOURCE_DIR}/scenarios/engine.required")
    # The same comparison for every behavior of the corpus, each driven by a
    # scenario the test makes up. A second seed gives each another one.
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/engine-corpus")
    foreach(seed IN ITEMS first second)
        add_test(NAME nmf_file_engine_corpus_${seed}
            COMMAND test_nmf_engine "${libnmo_DATA_DIR}"
                "${CMAKE_CURRENT_BINARY_DIR}/engine-corpus"
                "${hosts}/all.list"
                "${CMAKE_CURRENT_SOURCE_DIR}/corpus/engine.required" ${seed}
                "${CMAKE_CURRENT_SOURCE_DIR}/libnmo-corpus.tsv")
    endforeach()
    # Both write the harness of a source under the source's name.
    set_tests_properties(nmf_file_engine_corpus_first nmf_file_engine_corpus_second
        PROPERTIES RESOURCE_LOCK nmf_engine_corpus)

    if(TARGET nmf::libnmo_engine)
        add_executable(test_nmf_libnmo_runtime libnmo_runtime_test.c kernel_probe.c libnmo_scenario.c engine_harness.c)
        target_link_libraries(test_nmf_libnmo_runtime PRIVATE nmf::libnmo_engine nmo::bb_virtools)
        target_include_directories(test_nmf_libnmo_runtime PRIVATE "${NMF_SOURCE_ROOT}" "${NMF_YYJSON_DIR}/src")
        target_compile_features(test_nmf_libnmo_runtime PRIVATE c_std_17)
        if(Python3_Interpreter_FOUND AND NMF_LEAN)
            add_test(NAME nmf_file_kernel_conformance COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/test_kernel.py" --lean "${NMF_LEAN}"
                --runtime "$<TARGET_FILE:test_nmf_libnmo_runtime>" --data "${libnmo_DATA_DIR}")
        endif()
        file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/engine-registered")
        # Run every current scenario independently of the H8-only harness
        # fixtures. These three still contain explicit data or pulse links.
        set(pulse_scenarios ${scenario_files})
        list(FILTER pulse_scenarios EXCLUDE REGEX "/(beside-structure|internal-pulses|lazy-wire)[.]scn$")
        list(JOIN pulse_scenarios "\n" pulse_scenario_lines)
        file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/pulses.list" "${pulse_scenario_lines}\n")
        file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/engine-pulses")
        add_test(NAME nmf_pulse_scenarios
            COMMAND test_nmf_libnmo_runtime "${libnmo_DATA_DIR}"
                "${CMAKE_CURRENT_BINARY_DIR}/engine-pulses" "${CMAKE_CURRENT_BINARY_DIR}/pulses.list")
        add_test(NAME nmf_file_registered
            COMMAND test_nmf_libnmo_runtime "${libnmo_DATA_DIR}"
                "${CMAKE_CURRENT_BINARY_DIR}/engine-registered"
                "${CMAKE_CURRENT_BINARY_DIR}/scenarios.list"
                "${hosts}/runs.list" "${hosts}/variants.list")
        if(TARGET nmf_cli)
            set_tests_properties(nmf_file_managed_messages PROPERTIES FIXTURES_SETUP message_regions)
            add_test(NAME nmf_file_message_lift
                COMMAND "${CMAKE_COMMAND}" "-DCLI=$<TARGET_FILE:nmf_cli>"
                    "-DSEMANTICS=$<TARGET_FILE:test_nmf_semantics>"
                    "-DRUNTIME=$<TARGET_FILE:test_nmf_libnmo_runtime>"
                    "-DDATA_DIR=${libnmo_DATA_DIR}"
                    "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/message-lift"
                    "-DMANAGED=${CMAKE_CURRENT_BINARY_DIR}/managed-messages"
                    "-DMESSAGE_LIST=${message_list}"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/file_message_lift.cmake")
            set_tests_properties(nmf_file_message_lift PROPERTIES FIXTURES_REQUIRED message_regions)
            set_tests_properties(nmf_file_managed_scenarios PROPERTIES FIXTURES_SETUP scenario_regions)
            add_test(NAME nmf_file_protocol_lift
                COMMAND "${CMAKE_COMMAND}" "-DCLI=$<TARGET_FILE:nmf_cli>"
                    "-DSEMANTICS=$<TARGET_FILE:test_nmf_semantics>"
                    "-DRUNTIME=$<TARGET_FILE:test_nmf_libnmo_runtime>"
                    "-DDATA_DIR=${libnmo_DATA_DIR}"
                    "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/protocol-lift"
                    "-DMANAGED=${CMAKE_CURRENT_BINARY_DIR}/managed-scenarios"
                    "-DSCENARIOS=${CMAKE_CURRENT_BINARY_DIR}/scenarios.list"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/file_protocol_lift.cmake")
            set_tests_properties(nmf_file_protocol_lift PROPERTIES FIXTURES_REQUIRED scenario_regions)
        endif()
    endif()
endif()

if(NMF_INSTALL AND TARGET nmf::libnmo_engine AND libnmo_DIR AND NOT CMAKE_CROSSCOMPILING)
    # Link the installed consumer with the same instrumentation as the
    # static libraries, including flags defined only for the active config.
    set(consumer_flags "")
    set(consumer_configs ${CMAKE_CONFIGURATION_TYPES} ${CMAKE_BUILD_TYPE})
    list(REMOVE_DUPLICATES consumer_configs)
    foreach(config IN LISTS consumer_configs)
        string(TOUPPER "${config}" upper)
        string(APPEND consumer_flags "$<$<CONFIG:${config}>:${CMAKE_C_FLAGS_${upper}}>")
    endforeach()
    add_test(NAME nmf_libnmo_engine_install
        COMMAND "${CMAKE_COMMAND}"
            "-DBUILD_DIR=${PROJECT_BINARY_DIR}"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/libnmo-engine-install"
            "-DBINDIR=${CMAKE_INSTALL_BINDIR}"
            "-DLIBRARY=${NMF_LIBRARY_INSTALL_DIR}"
            "-DEXE_SUFFIX=${CMAKE_EXECUTABLE_SUFFIX}"
            "-DGENERATOR=${CMAKE_GENERATOR}"
            "-DGENERATOR_PLATFORM=${CMAKE_GENERATOR_PLATFORM}"
            "-DGENERATOR_TOOLSET=${CMAKE_GENERATOR_TOOLSET}"
            "-DCONFIG=$<CONFIG>"
            "-DCOMPILER=${CMAKE_C_COMPILER}"
            "-DLAUNCHER=${CMAKE_C_COMPILER_LAUNCHER}"
            "-DC_FLAGS=${CMAKE_C_FLAGS}" "-DCONFIG_FLAGS=${consumer_flags}"
            "-DLIBNMO_DIR=${libnmo_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/libnmo_engine_install.cmake")
endif()

# The same comparison against a live NeMo2 CKContext built through nmf::ck2.
if(TARGET nmf::ck2 AND TARGET Logics AND TARGET ParameterOperations)
    add_executable(test_nmf_ck2_engine ck2_engine_test.cpp engine_harness.c)
    target_link_libraries(test_nmf_ck2_engine PRIVATE nmf::ck2 nmf::build CK2)
    target_compile_features(test_nmf_ck2_engine PRIVATE c_std_17 cxx_std_17)
    add_test(NAME nmf_ck2_engine
        COMMAND test_nmf_ck2_engine
            "$<TARGET_FILE:Logics>"
            "$<TARGET_FILE:ParameterOperations>"
            "${CMAKE_CURRENT_BINARY_DIR}/scenarios.list"
            "${CMAKE_CURRENT_SOURCE_DIR}/scenarios/engine.required")
    foreach(seed IN ITEMS first second)
        add_test(NAME nmf_ck2_engine_corpus_${seed}
            COMMAND test_nmf_ck2_engine
                "$<TARGET_FILE:Logics>"
                "$<TARGET_FILE:ParameterOperations>"
                "${CMAKE_CURRENT_BINARY_DIR}/corpus-tracked.list"
                "${CMAKE_CURRENT_SOURCE_DIR}/corpus/engine.required" ${seed})
    endforeach()

    add_executable(test_nmf_ck2_runtime ck2_runtime_test.cpp engine_harness.c)
    target_link_libraries(test_nmf_ck2_runtime PRIVATE nmf::ck2 nmf::build CK2)
    target_compile_features(test_nmf_ck2_runtime PRIVATE c_std_17 cxx_std_17)
    add_test(NAME nmf_ck2_registered
        COMMAND test_nmf_ck2_runtime
            "$<TARGET_FILE:Logics>"
            "$<TARGET_FILE:ParameterOperations>"
            "${CMAKE_CURRENT_BINARY_DIR}/scenarios.list"
            "${CMAKE_CURRENT_BINARY_DIR}/corpus-tracked.list")
endif()

if(TARGET nmf_cli)
    add_test(NAME nmf_file_cli
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:nmf_cli>"
            "-DLIBRARY=${NMF_LIBRARY_DIR}"
            "-DDATA_DIR=${libnmo_DATA_DIR}"
            "-DSOURCE=${NMF_SOURCE_ROOT}/examples/merge.nmf"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/file-cli"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/file_cli.cmake")
    add_executable(make_nmf_legacy_operation legacy_operation_fixture.c)
    target_link_libraries(make_nmf_legacy_operation PRIVATE nmo::edit)
    target_compile_features(make_nmf_legacy_operation PRIVATE c_std_17)
    add_test(NAME nmf_file_instances
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:nmf_cli>"
            "-DLEGACY_OPERATION=$<TARGET_FILE:make_nmf_legacy_operation>"
            "-DDATA_DIR=${libnmo_DATA_DIR}"
            "-DLIBRARY=${NMF_LIBRARY_DIR}"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/file-instances"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/file_instances.cmake")
    add_executable(make_nmf_pulse_links pulse_link_fixture.c)
    target_link_libraries(make_nmf_pulse_links PRIVATE nmo::edit)
    target_compile_features(make_nmf_pulse_links PRIVATE c_std_17)
    add_test(NAME nmf_file_pulse_links
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:nmf_cli>"
            "-DFIXTURE=$<TARGET_FILE:make_nmf_pulse_links>"
            "-DFIXTURE_IDS=$<TARGET_FILE:find_nmf_fixture_ids>"
            "-DDATA_DIR=${libnmo_DATA_DIR}"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/file-pulse-links"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/file_pulse_links.cmake")
    add_test(NAME nmf_file_script_values
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:nmf_cli>"
            "-DMANAGER_FIXTURE=$<TARGET_FILE:make_nmf_pulse_names>"
            "-DDATA_DIR=${libnmo_DATA_DIR}"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/file-script-values"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/file_script_values.cmake")
    add_test(NAME nmf_file_script_refs
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:nmf_cli>"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/file-script-refs"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/file_script_refs.cmake")
    add_test(NAME nmf_file_setting_slots
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:nmf_cli>"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/file-setting-slots"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/file_setting_slots.cmake")
    add_executable(make_nmf_pulse_names pulse_name_fixture.c)
    target_link_libraries(make_nmf_pulse_names PRIVATE nmo::edit)
    target_compile_features(make_nmf_pulse_names PRIVATE c_std_17)
    add_test(NAME nmf_file_pulse_names
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:nmf_cli>"
            "-DFIXTURE=$<TARGET_FILE:make_nmf_pulse_names>"
            "-DDATA_DIR=${libnmo_DATA_DIR}"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/file-pulse-names"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/file_pulse_names.cmake")
    add_test(NAME nmf_file_pulse_graphs
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:nmf_cli>"
            "-DFIXTURE_IDS=$<TARGET_FILE:find_nmf_fixture_ids>"
            "-DDATA_DIR=${libnmo_DATA_DIR}"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/file-pulse-graphs"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/file_pulse_graphs.cmake")
    add_executable(make_nmf_retained_data retained_data_fixture.c)
    target_link_libraries(make_nmf_retained_data PRIVATE nmo::edit)
    target_compile_features(make_nmf_retained_data PRIVATE c_std_17)
    add_test(NAME nmf_file_nested_raw
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:nmf_cli>"
            "-DFIXTURE=$<TARGET_FILE:make_nmf_pulse_links>"
            "-DDATA_FIXTURE=$<TARGET_FILE:make_nmf_retained_data>"
            "-DDATA_DIR=${libnmo_DATA_DIR}"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/file-nested-raw"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/file_nested_raw.cmake")
    add_test(NAME nmf_file_data_slots
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:nmf_cli>"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/file-data-slots"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/file_data_slots.cmake")
    add_executable(check_nmf_exposure expose_fixture.c)
    target_link_libraries(check_nmf_exposure PRIVATE nmo::edit)
    target_compile_features(check_nmf_exposure PRIVATE c_std_17)
    add_test(NAME nmf_file_data_links
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:nmf_cli>"
            "-DEXPOSURE_FIXTURE=$<TARGET_FILE:check_nmf_exposure>"
            "-DDATA_FIXTURE=$<TARGET_FILE:make_nmf_retained_data>"
            "-DDATA_DIR=${libnmo_DATA_DIR}"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/file-data-links"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/file_data_links.cmake")
    add_executable(make_nmf_target_slots target_slot_fixture.c)
    target_link_libraries(make_nmf_target_slots PRIVATE nmo::edit)
    target_compile_features(make_nmf_target_slots PRIVATE c_std_17)
    add_test(NAME nmf_file_targets
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:nmf_cli>"
            "-DFIXTURE=$<TARGET_FILE:make_nmf_target_slots>"
            "-DDATA_DIR=${libnmo_DATA_DIR}"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/file-targets"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/file_targets.cmake")
    if(NOT TARGET make_nmf_multiple_roots)
        add_executable(make_nmf_multiple_roots multiple_roots_fixture.c)
        target_link_libraries(make_nmf_multiple_roots PRIVATE nmo::edit)
        target_compile_features(make_nmf_multiple_roots PRIVATE c_std_17)
    endif()
    add_test(NAME nmf_file_multiple_roots
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:nmf_cli>"
            "-DFIXTURE=$<TARGET_FILE:make_nmf_multiple_roots>"
            "-DDATA_DIR=${libnmo_DATA_DIR}"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/file-multiple-roots"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/file_multiple_roots.cmake")
    add_executable(make_nmf_object_model object_model_fixture.c)
    target_link_libraries(make_nmf_object_model PRIVATE nmo::edit)
    target_compile_features(make_nmf_object_model PRIVATE c_std_17)
    if(TARGET nmf_libnmo_engine AND TARGET nmo::bb_virtools)
        add_executable(test_nmf_document_dispatch document_dispatch_test.c document_original.c document_route_host.c engine_harness.c)
        target_link_libraries(test_nmf_document_dispatch PRIVATE nmf::libnmo_engine nmo::bb_virtools)
        foreach(pack IN ITEMS terratools physics)
            if(TARGET nmo::bb_${pack})
                target_link_libraries(test_nmf_document_dispatch PRIVATE nmo::bb_${pack})
                string(TOUPPER "${pack}" pack_upper)
                target_compile_definitions(test_nmf_document_dispatch PRIVATE NMF_TEST_${pack_upper})
            endif()
        endforeach()
        target_compile_features(test_nmf_document_dispatch PRIVATE c_std_17)
        set(dispatch_test "-DDISPATCH_TEST=$<TARGET_FILE:test_nmf_document_dispatch>")
        add_test(NAME nmf_file_flow_routes
            COMMAND "${CMAKE_COMMAND}" "${dispatch_test}" "-DCLI=$<TARGET_FILE:nmf_cli>"
                "-DDATA_DIR=${libnmo_DATA_DIR}" "-DLIBRARY=${NMF_LIBRARY_DIR}"
                "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/file-flow-routes"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/file_flow_routes.cmake")
        add_test(NAME nmf_file_compact_nodes
            COMMAND "${CMAKE_COMMAND}" "-DCLI=$<TARGET_FILE:nmf_cli>"
                "-DDATA_DIR=${libnmo_DATA_DIR}" "-DLIBRARY=${NMF_LIBRARY_DIR}"
                "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/file-compact-nodes"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/file_compact_nodes.cmake")
        add_test(NAME nmf_file_forward_handler
            COMMAND "${CMAKE_COMMAND}" "-DCLI=$<TARGET_FILE:nmf_cli>" "${dispatch_test}"
                "-DCORPUS=$<TARGET_FILE:test_nmf_corpus>"
                "-DDATA_DIR=${libnmo_DATA_DIR}" "-DLIBRARY=${NMF_LIBRARY_DIR}"
                "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/file-forward-handler"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/file_forward_handler.cmake")
        if(Python3_Interpreter_FOUND)
            if(TARGET test_nmf_structural_corpus)
                add_executable(test_nmf_recovered_pulses recovered_pulses.c engine_harness.c)
                target_link_libraries(test_nmf_recovered_pulses PRIVATE nmf::libnmo_engine nmo::bb_virtools)
                target_compile_features(test_nmf_recovered_pulses PRIVATE c_std_17)
                add_test(NAME nmf_file_recovered_corpus
                    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/test_recovered_corpus.py"
                        "$<TARGET_FILE:nmf_cli>" "$<TARGET_FILE:test_nmf_recovered_pulses>"
                        "${libnmo_DATA_DIR}" "${NMF_LIBRARY_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/recovered"
                        "$<TARGET_FILE:make_nmf_pulse_names>")
            endif()
            set(specialization_runtime)
            if(TARGET test_nmf_libnmo_runtime)
                set(specialization_runtime "$<TARGET_FILE:test_nmf_libnmo_runtime>")
            endif()
            add_test(NAME nmf_file_detached_sources
                COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/test_detached_sources.py"
                    "$<TARGET_FILE:nmf_cli>" "${NMF_LIBRARY_DIR}" "${libnmo_DATA_DIR}"
                    "${CMAKE_CURRENT_BINARY_DIR}/extensions.list" "$<TARGET_FILE:test_nmf_document_dispatch>")
            add_test(NAME nmf_file_specialization
                COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/test_specialization.py"
                    "$<TARGET_FILE:nmf_cli>" "${NMF_LIBRARY_DIR}" "${libnmo_DATA_DIR}"
                    "$<TARGET_FILE:test_nmf_scenarios>" ${specialization_runtime})
            set(evidence_fixture)
            if(TARGET nmf::libnmo_engine AND TARGET nmo::bb_virtools)
                add_executable(make_nmf_evidence_entity evidence_entity_fixture.c)
                target_link_libraries(make_nmf_evidence_entity PRIVATE nmo::edit)
                target_compile_features(make_nmf_evidence_entity PRIVATE c_std_17)
                set(evidence_fixture "$<TARGET_FILE:make_nmf_evidence_entity>")
            endif()
            add_test(NAME nmf_file_evidence
                COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/test_evidence_files.py"
                    "$<TARGET_FILE:nmf_cli>" "${NMF_LIBRARY_DIR}" "${libnmo_DATA_DIR}" ${evidence_fixture})
            add_test(NAME nmf_file_document_routes
                COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/test_document_routes.py"
                    "$<TARGET_FILE:nmf_cli>" "$<TARGET_FILE:test_nmf_document_dispatch>"
                    "${libnmo_DATA_DIR}" "${NMF_LIBRARY_DIR}")
            add_test(NAME nmf_document_replay_diagnostics
                COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/test_document_inventory.py")
        endif()
    endif()
    add_test(NAME nmf_file_document_model
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:nmf_cli>"
            "-DDATA_DIR=${libnmo_DATA_DIR}"
            ${dispatch_test}
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/file-document-model"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/file_document_model.cmake")
    add_test(NAME nmf_file_object_model
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:nmf_cli>"
            "-DFIXTURE=$<TARGET_FILE:make_nmf_object_model>"
            "-DDATA_DIR=${libnmo_DATA_DIR}"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/file-object-model"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/file_object_model.cmake")
    add_executable(make_nmf_document_root document_root_fixture.c)
    target_link_libraries(make_nmf_document_root PRIVATE nmo::edit)
    target_compile_features(make_nmf_document_root PRIVATE c_std_17)
    add_test(NAME nmf_file_document_root
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:nmf_cli>"
            "-DFIXTURE=$<TARGET_FILE:make_nmf_document_root>"
            "-DDATA_DIR=${libnmo_DATA_DIR}"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/file-document-root"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/file_document_root.cmake")
    add_test(NAME nmf_file_scene_overlay
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:nmf_cli>"
            "-DFIXTURE=$<TARGET_FILE:make_nmf_object_model>"
            "-DDATA_DIR=${libnmo_DATA_DIR}"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/file-scene-overlay"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/file_scene_overlay.cmake")
    add_executable(make_nmf_material_textures material_texture_fixture.c)
    target_link_libraries(make_nmf_material_textures PRIVATE nmo::edit)
    target_compile_features(make_nmf_material_textures PRIVATE c_std_17)
    add_test(NAME nmf_file_material_textures
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:nmf_cli>"
            "-DFIXTURE=$<TARGET_FILE:make_nmf_material_textures>"
            "-DDATA_DIR=${libnmo_DATA_DIR}"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/file-material-textures"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/file_material_textures.cmake")
    add_executable(make_nmf_level_scenes level_scene_fixture.c)
    target_link_libraries(make_nmf_level_scenes PRIVATE nmo::edit)
    target_compile_features(make_nmf_level_scenes PRIVATE c_std_17)
    add_test(NAME nmf_file_level_scenes
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:nmf_cli>"
            "-DFIXTURE=$<TARGET_FILE:make_nmf_level_scenes>"
            "-DDATA_DIR=${libnmo_DATA_DIR}"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/file-level-scenes"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/file_level_scenes.cmake")
    add_executable(make_nmf_entity_hierarchy entity_hierarchy_fixture.c)
    target_link_libraries(make_nmf_entity_hierarchy PRIVATE nmo::edit)
    target_compile_features(make_nmf_entity_hierarchy PRIVATE c_std_17)
    add_test(NAME nmf_file_entity_hierarchy
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:nmf_cli>"
            "-DFIXTURE=$<TARGET_FILE:make_nmf_entity_hierarchy>"
            "-DDATA_DIR=${libnmo_DATA_DIR}"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/file-entity-hierarchy"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/file_entity_hierarchy.cmake")
    add_executable(make_nmf_entity_transforms entity_transform_fixture.c)
    target_link_libraries(make_nmf_entity_transforms PRIVATE nmo::edit)
    target_compile_features(make_nmf_entity_transforms PRIVATE c_std_17)
    add_test(NAME nmf_file_entity_transforms
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:nmf_cli>"
            "-DFIXTURE=$<TARGET_FILE:make_nmf_entity_transforms>"
            "-DDATA_DIR=${libnmo_DATA_DIR}"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/file-entity-transforms"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/file_entity_transforms.cmake")
    add_executable(make_nmf_entity_meshes entity_mesh_fixture.c)
    target_link_libraries(make_nmf_entity_meshes PRIVATE nmo::edit)
    target_compile_features(make_nmf_entity_meshes PRIVATE c_std_17)
    add_test(NAME nmf_file_entity_meshes
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:nmf_cli>"
            "-DFIXTURE=$<TARGET_FILE:make_nmf_entity_meshes>"
            "-DDATA_DIR=${libnmo_DATA_DIR}"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/file-entity-meshes"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/file_entity_meshes.cmake")
    add_test(NAME nmf_file_integer_comparison
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:nmf_cli>"
            "-DLIBRARY=${NMF_LIBRARY_DIR}"
            "-DDATA_DIR=${libnmo_DATA_DIR}"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/integer-comparison"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/scenarios/int32-comparison.nmf"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/integer_comparison_cli.cmake")
    add_test(NAME nmf_file_integer_arithmetic
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:nmf_cli>"
            "-DLIBRARY=${NMF_LIBRARY_DIR}"
            "-DDATA_DIR=${libnmo_DATA_DIR}"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/integer-arithmetic"
            "-DSCENARIOS=${CMAKE_CURRENT_SOURCE_DIR}/scenarios"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/integer_arithmetic_cli.cmake")
    add_test(NAME nmf_library_generated
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:nmf_cli>"
            "-DEXPORT=${libnmo_DATA_DIR}"
            "-DLIBRARY=${NMF_LIBRARY_DIR}"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/library-generated"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/library_generated.cmake")
    add_executable(find_nmf_fixture_ids fixture_ids.c)
    target_link_libraries(find_nmf_fixture_ids PRIVATE nmo::edit)
    target_compile_features(find_nmf_fixture_ids PRIVATE c_std_17)
    add_test(NAME nmf_file_regions
        COMMAND "${CMAKE_COMMAND}"
            "-DCLI=$<TARGET_FILE:nmf_cli>"
            "-DFIXTURE_IDS=$<TARGET_FILE:find_nmf_fixture_ids>"
            "-DDATA_DIR=${libnmo_DATA_DIR}"
            "-DLIBRARY=${NMF_LIBRARY_DIR}"
            "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/file-regions"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/file_regions.cmake")
endif()

if(Python3_Interpreter_FOUND)
    add_test(NAME nmf_contracts_syntax COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/test_contracts.py" "$<TARGET_FILE:test_nmf_corpus>")
    if(TARGET test_nmf_engine AND TARGET nmf_cli AND TARGET nmf_unit)
        add_test(NAME nmf_saved_paths COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/test_saved_paths.py" "$<TARGET_FILE:nmf_cli>"
            "$<TARGET_FILE:nmf_unit>" "${libnmo_DATA_DIR}")
        add_test(NAME nmf_pulses COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/test_pulses.py" "$<TARGET_FILE:nmf_cli>"
            "$<TARGET_FILE:test_nmf_engine>" "${libnmo_DATA_DIR}" "$<TARGET_FILE:test_nmf_libnmo_runtime>"
            "$<TARGET_FILE:test_nmf_events>")
        add_test(NAME nmf_resources COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/test_resources.py" "$<TARGET_FILE:nmf_cli>"
            "$<TARGET_FILE:test_nmf_engine>" "${libnmo_DATA_DIR}" ${nmf_video_reference})
        add_test(NAME nmf_actions COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/test_actions.py" "$<TARGET_FILE:nmf_cli>" "$<TARGET_FILE:nmf_unit>"
            "$<TARGET_FILE:test_nmf_engine>" "${libnmo_DATA_DIR}" "$<TARGET_FILE:test_nmf_libnmo_runtime>")
        # nemoflow-unit takes the catalog from the environment alone.
        set_tests_properties(nmf_actions PROPERTIES ENVIRONMENT "NMO_DATA_DIR=${libnmo_DATA_DIR}")
        add_test(NAME nmf_assembly COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/test_assembly.py" "$<TARGET_FILE:nmf_cli>"
            "$<TARGET_FILE:nmf_unit>" "$<TARGET_FILE:test_nmf_engine>" "${libnmo_DATA_DIR}")
        add_test(NAME nmf_contracts_runtime COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/test_contracts.py" "$<TARGET_FILE:nmf_cli>"
            "$<TARGET_FILE:test_nmf_engine>" "${libnmo_DATA_DIR}" "$<TARGET_FILE:nmf_unit>"
            "$<TARGET_FILE:test_nmf_scenarios>")
    endif()
endif()
