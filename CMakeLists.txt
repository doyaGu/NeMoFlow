cmake_minimum_required(VERSION 3.15)

project(NeMoFlow VERSION 0.2.0 LANGUAGES C)

set(NMF_SOURCE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
# Sources and tests hold UTF-8 text, which MSVC otherwise reads in the
# system's code page.
if(MSVC)
    add_compile_options(/utf-8)
endif()
# Built on its own, or as part of another project (add_subdirectory or
# FetchContent). As a part it builds its libraries only, unless asked for
# more, and leaves the project's own settings alone.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(nmf_top_level ON)
    include(CTest)
    set(nmf_tests_default ${BUILD_TESTING})
else()
    set(nmf_top_level OFF)
    set(nmf_tests_default OFF)
endif()

option(NMF_WITH_LIBNMO "Build the libnmo binding (nmf::libnmo), with libnmo's nmo::edit" OFF)
option(NMF_WITH_CK2 "Build the CK2 catalog binding, with a CK2 target supplied by the host" OFF)
option(NMF_BUILD_CLI "Build the nemoflow command line tool; needs NMF_WITH_LIBNMO" ${nmf_top_level})
option(NMF_BUILD_TESTS "Build NeMoFlow tests" ${nmf_tests_default})
option(NMF_INSTALL "Install NeMoFlow's libraries, headers and package files" ${nmf_top_level})
set(NMF_YYJSON_DIR "${CMAKE_CURRENT_SOURCE_DIR}/deps/yyjson")
include(GNUInstallDirs)
# The libraries generated from the original (library/): where they are
# installed. The command line looks there, then in the source tree's, after
# the directories it is given.
set(NMF_LIBRARY_DIR "${CMAKE_CURRENT_SOURCE_DIR}/library")
set(NMF_LIBRARY_INSTALL_DIR "${CMAKE_INSTALL_DATADIR}/nemoflow/library")
set(NMF_DEFAULT_LIBRARY_DIR "${CMAKE_INSTALL_FULLDATADIR}/nemoflow/library" CACHE PATH
    "Where the nemoflow command looks for installed libraries")
include(CMakePackageConfigHelpers)
set(nmf_public_include "${CMAKE_CURRENT_SOURCE_DIR}/include")

add_library(nmf_core_objects OBJECT
    src/core.c
    src/language/lexer.c
    src/language/literal.c
    src/language/loops.c
    src/language/parser.c
    src/language/printer.c
    src/language/trivia.c
    src/language/compare.c
    src/language/rename.c
    src/language/features.c
    src/language/facts.c
    src/language/source.c
    src/documents/objects.c
    src/documents/edit.c
    src/documents/indexed_objects.c
    src/documents/document_scripts.c
    src/language/readable.c
    src/language/selector.c
    src/language/imports.c
    src/language/static.c
    src/language/connections.c
    src/language/elaborate.c
    src/language/specialize.c
    src/language/generate.c
    src/language/setting_slots.c
    src/language/library_path.c
    src/language/scope.c
    src/language/type.c
    src/language/operation.c
    src/language/operation_body.c
    src/language/block.c
    src/language/block_graph.c
    src/behavior/check.c
    src/language/expression.c
    src/behavior/bounds.c
    src/behavior/world.c
    src/behavior/interpret.c
    src/behavior/effects.c
    src/behavior/evaluate.c
    src/behavior/conflicts.c
    src/behavior/schedule.c
    src/behavior/desugar.c
    src/behavior/steps_print.c
    src/behavior/execute.c
    src/behavior/compute.c
    src/behavior/fold.c
    src/model/arena.c
    src/model/diagnostic.c
    src/model/number.c
    src/model/support.c
    src/model/sha256.c
    src/model/set.c
    src/model/original_values.c
    src/model/member_text.c
    src/model/angle.c
    src/model/behavior_flags.c
    src/model/parameter_types.c
    src/synthesis/blocks.c
    src/synthesis/bodies.c
    src/synthesis/entities.c
    src/synthesis/integer.c
    src/synthesis/timers.c
    src/synthesis/protocol.c
    src/synthesis/needs.c
)
target_include_directories(nmf_core_objects PRIVATE
    "${nmf_public_include}"
    "${NMF_YYJSON_DIR}/src"
)
# The bundled JSON implementation, under NeMoFlow's own names so that it
# cannot clash with another copy of yyjson in the same program.
target_sources(nmf_core_objects PRIVATE src/model/json.c)
set_target_properties(nmf_core_objects PROPERTIES
    C_STANDARD 17
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
)

add_library(nmf_core STATIC $<TARGET_OBJECTS:nmf_core_objects>)
add_library(nmf::core ALIAS nmf_core)
target_include_directories(nmf_core PUBLIC
    $<BUILD_INTERFACE:${nmf_public_include}>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE
    "${NMF_YYJSON_DIR}/src"
)
set_target_properties(nmf_core PROPERTIES POSITION_INDEPENDENT_CODE ON EXPORT_NAME core)
if(UNIX)
    target_link_libraries(nmf_core PUBLIC m)
endif()

# Isolate the module migration until the corpus and release CLI switch together.
# Only the full suite stages the candidate for installed-consumer tests.
option(NMF_BUILD_UNITS "Build only the candidate module front end" OFF)
option(NMF_MODULE_SUITE "Run the full migration suite with the module frontend" OFF)
if(NMF_MODULE_SUITE)
    set(NMF_BUILD_UNITS ON)
endif()
if(NMF_BUILD_UNITS)
    target_compile_definitions(nmf_core_objects PRIVATE NMF_UNIT_FRONTEND=1)
    add_library(nmf_units STATIC src/files/units.c src/language/unit_link.c adapters/posix/unit_path.c)
    add_library(nmf::units ALIAS nmf_units)
    target_link_libraries(nmf_units PUBLIC nmf::core)
    target_compile_features(nmf_units PRIVATE c_std_17)
    add_executable(nmf_unit cli/unit.c)
    set_target_properties(nmf_unit PROPERTIES OUTPUT_NAME nemoflow-unit INSTALL_RPATH_USE_LINK_PATH ON)
    target_compile_features(nmf_unit PRIVATE c_std_17)
    if(NMF_BUILD_TESTS)
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
        add_executable(test_nmf_unit_tree tests/unit_tree.c)
        target_link_libraries(test_nmf_unit_tree PRIVATE nmf::core)
        target_include_directories(test_nmf_unit_tree PRIVATE "${NMF_YYJSON_DIR}/src")
        target_compile_features(test_nmf_unit_tree PRIVATE c_std_17)
        add_test(NAME nmf_units COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/units.py" $<TARGET_FILE:nmf_unit> $<TARGET_FILE:test_nmf_unit_tree>)
    endif()
    if(NOT NMF_WITH_LIBNMO)
        target_link_libraries(nmf_unit PRIVATE nmf_units)
        if(NOT NMF_MODULE_SUITE)
            return()
        endif()
    endif()
    if(NOT NMF_MODULE_SUITE)
        set(NMF_INSTALL OFF)
        set(NMF_BUILD_CLI OFF)
    endif()
endif()

add_library(nmf_regions STATIC
    src/decompile/flow.c
    src/decompile/parameter_names.c
    src/decompile/pulse.c
    src/decompile/value_names.c
    src/decompile/view.c
    src/regions/anchors.c
    src/regions/control.c
    src/regions/control_model.c
    src/regions/exterior.c
    src/regions/fingerprint.c
    src/regions/layout.c
    src/regions/ledger.c
    src/regions/link_references.c
    src/regions/origin.c
    src/regions/plan.c
    src/regions/schedule.c
    src/verification/managed.c
    src/verification/snapshot.c
)
add_library(nmf::regions ALIAS nmf_regions)
target_link_libraries(nmf_regions PUBLIC nmf::core)
target_compile_features(nmf_regions PRIVATE c_std_17)
set_target_properties(nmf_regions PROPERTIES
    C_STANDARD 17
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
    EXPORT_NAME regions
)

add_library(nmf_files STATIC
    src/app/file_workflow.c
    src/artifacts/publication.c
    src/artifacts/manifest.c
    src/files/fs.c
    src/files/artifact.c
    src/files/patch.c
    src/files/import.c
    src/files/raw_source.c
)
add_library(nmf::files ALIAS nmf_files)
target_link_libraries(nmf_files PUBLIC nmf::regions)
target_include_directories(nmf_files PRIVATE "${NMF_YYJSON_DIR}/src")
target_compile_features(nmf_files PRIVATE c_std_17)
set_target_properties(nmf_files PROPERTIES
    C_STANDARD 17
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
    EXPORT_NAME files
)

add_library(nmf_workflow INTERFACE)
add_library(nmf::workflow ALIAS nmf_workflow)
target_link_libraries(nmf_workflow INTERFACE nmf::files)
set_target_properties(nmf_workflow PROPERTIES EXPORT_NAME workflow)

# What turns declarations into objects of a host, through the host interface.
add_library(nmf_build STATIC
    src/build/prototypes.c
    src/build/values.c
    src/build/structure.c
    src/build/dependency_graph.c
    src/build/pulse_cycles.c
    src/build/control_budget.c
    src/build/declare.c
    src/build/region_source.c
    src/build/layout.c
    src/build/lower.c
    src/build/ports.c
    src/build/emit.c
    src/build/script.c
    src/build/catalog.c
    src/build/contract.c
    src/build/contract_type.c
    src/build/contract_operation.c
    src/build/library.c
)
add_library(nmf::build ALIAS nmf_build)
target_link_libraries(nmf_build PUBLIC nmf::core PRIVATE nmf::regions)
target_compile_features(nmf_build PRIVATE c_std_17)
set_target_properties(nmf_build PROPERTIES POSITION_INDEPENDENT_CODE ON EXPORT_NAME build)

# Host-agnostic runtime for registered defined identity blocks (step form).
add_library(nmf_runtime STATIC
    src/runtime/runtime.c
)
add_library(nmf::runtime ALIAS nmf_runtime)
target_link_libraries(nmf_runtime PUBLIC nmf::core)
target_compile_features(nmf_runtime PRIVATE c_std_17)
set_target_properties(nmf_runtime PROPERTIES POSITION_INDEPENDENT_CODE ON EXPORT_NAME runtime)

if(NMF_WITH_LIBNMO)
    # A project that builds libnmo itself has its targets already.
    if(NOT TARGET nmo::edit)
        find_package(libnmo 0.3 CONFIG REQUIRED COMPONENTS edit OPTIONAL_COMPONENTS engine bb_virtools)
    endif()
    add_subdirectory(adapters/libnmo)
    if(NMF_BUILD_UNITS)
        target_compile_definitions(nmf_libnmo PRIVATE NMF_UNIT_FRONTEND=1)
        target_compile_definitions(nmf_unit PRIVATE NMF_UNIT_NATIVE=1)
        target_link_libraries(nmf_unit PRIVATE nmf::libnmo)
        target_link_libraries(nmf_libnmo PUBLIC nmf_units)
        if(NOT NMF_MODULE_SUITE)
            add_subdirectory(cli)
        endif()
        if(NMF_BUILD_TESTS)
            add_executable(make_nmf_multiple_roots tests/multiple_roots_fixture.c)
            target_link_libraries(make_nmf_multiple_roots PRIVATE nmo::edit)
            target_compile_features(make_nmf_multiple_roots PRIVATE c_std_17)
            add_executable(test_nmf_unit_refresh tests/unit_refresh.c)
            target_link_libraries(test_nmf_unit_refresh PRIVATE nmf::libnmo)
            target_compile_features(test_nmf_unit_refresh PRIVATE c_std_17)
            add_executable(test_nmf_unit_instances tests/unit_instances.c)
            target_link_libraries(test_nmf_unit_instances PRIVATE nmo::edit)
            if(TARGET nmo::engine AND TARGET nmo::bb_virtools)
                target_link_libraries(test_nmf_unit_instances PRIVATE nmo::engine nmo::bb_virtools)
                target_compile_definitions(test_nmf_unit_instances PRIVATE NMF_UNIT_ENGINE=1)
                set(nmf_unit_engine_argument --engine)
            endif()
            target_compile_features(test_nmf_unit_instances PRIVATE c_std_17)
            add_test(NAME nmf_unit_build COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit_build.py"
                $<TARGET_FILE:nmf_unit> $<TARGET_FILE:test_nmf_unit_instances> ${nmf_unit_engine_argument}
                --refresh $<TARGET_FILE:test_nmf_unit_refresh>)
        endif()
        if(NOT NMF_MODULE_SUITE)
            return()
        endif()
    endif()
    if(NMF_BUILD_CLI)
        add_subdirectory(cli)
    endif()
endif()

if(NMF_WITH_CK2)
    if(NOT TARGET CK2)
        message(FATAL_ERROR "NMF_WITH_CK2 requires the host to add its CK2 target first")
    endif()
    enable_language(CXX)
    add_subdirectory(adapters/ck2)
endif()

if(NMF_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(NOT NMF_INSTALL)
    return()
endif()
if(NMF_MODULE_SUITE)
    set_target_properties(nmf_units PROPERTIES EXPORT_NAME units)
    install(TARGETS nmf_units EXPORT NeMoFlowTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
    install(TARGETS nmf_unit RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
    install(FILES include/nmf/unit.h DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/nmf")
endif()
install(TARGETS nmf_core nmf_build nmf_runtime nmf_regions nmf_files nmf_workflow
    EXPORT NeMoFlowTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
install(FILES include/nmf/effects.h include/nmf/semantics.h include/nmf/common.h include/nmf/syntax.h include/nmf/behavior.h
              include/nmf/block.h include/nmf/steps.h include/nmf/interpreter.h include/nmf/native.h
              include/nmf/core.h include/nmf/host.h include/nmf/build.h include/nmf/runtime.h
              include/nmf/workflow.h include/nmf/files.h include/nmf/library.h include/nmf/export.h
              include/nmf/region.h include/nmf/schedule.h include/nmf/block_ids.h
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/nmf")
install(DIRECTORY library/ DESTINATION "${NMF_LIBRARY_INSTALL_DIR}" FILES_MATCHING PATTERN "*.nmf")
install(FILES LICENSE README.md DESTINATION "${CMAKE_INSTALL_DOCDIR}")
install(FILES deps/yyjson/LICENSE DESTINATION "${CMAKE_INSTALL_DOCDIR}/third-party" RENAME yyjson-LICENSE)

set(nmf_cmake_dir "${CMAKE_INSTALL_LIBDIR}/cmake/NeMoFlow")
install(EXPORT NeMoFlowTargets NAMESPACE nmf:: DESTINATION "${nmf_cmake_dir}")
if(NMF_WITH_LIBNMO)
    install(EXPORT NeMoFlowLibnmoTargets NAMESPACE nmf:: DESTINATION "${nmf_cmake_dir}")
endif()
set(nmf_install_libnmo_engine FALSE)
if(TARGET nmf_libnmo_engine)
    set(nmf_install_libnmo_engine TRUE)
    install(EXPORT NeMoFlowLibnmoEngineTargets NAMESPACE nmf:: DESTINATION "${nmf_cmake_dir}")
endif()
configure_package_config_file(cmake/NeMoFlowConfig.cmake.in NeMoFlowConfig.cmake
    INSTALL_DESTINATION "${nmf_cmake_dir}")
write_basic_package_version_file(NeMoFlowConfigVersion.cmake COMPATIBILITY SameMinorVersion)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/NeMoFlowConfig.cmake"
              "${CMAKE_CURRENT_BINARY_DIR}/NeMoFlowConfigVersion.cmake"
    DESTINATION "${nmf_cmake_dir}")
