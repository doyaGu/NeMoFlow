cmake_minimum_required(VERSION 3.15)

project(NeMoFlow VERSION 0.1.0 LANGUAGES C)

set(NMF_SOURCE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    include(CTest)
endif()

option(NMF_WITH_LIBNMO "Build the Virtools file adapter and nemoflow CLI using installed libnmo" OFF)
option(NMF_BUILD_TESTS "Build NeMoFlow tests" ${BUILD_TESTING})
set(NMF_YYJSON_DIR "${CMAKE_CURRENT_SOURCE_DIR}/deps/yyjson")
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
set(nmf_public_include "${CMAKE_CURRENT_SOURCE_DIR}/include")

add_library(nmf_core_objects OBJECT
    src/core.c
    src/language/lexer.c
    src/language/literal.c
    src/language/parser.c
    src/language/printer.c
    src/language/compare.c
    src/language/features.c
    src/language/source.c
    src/language/imports.c
    src/language/static.c
    src/language/elaborate.c
    src/behavior/check.c
    src/behavior/bounds.c
    src/behavior/world.c
    src/behavior/interpret.c
    src/behavior/evaluate.c
    src/behavior/conflicts.c
    src/behavior/desugar.c
    src/behavior/steps_print.c
    src/behavior/execute.c
    src/behavior/compute.c
    src/behavior/fold.c
    src/model/arena.c
    src/model/diagnostic.c
    src/model/support.c
    src/model/sha256.c
    src/synthesis/blocks.c
    src/synthesis/bodies.c
    src/synthesis/timers.c
    src/synthesis/protocol.c
    src/synthesis/needs.c
)
target_include_directories(nmf_core_objects PRIVATE
    "${nmf_public_include}"
    "${NMF_YYJSON_DIR}/src"
)
set_target_properties(nmf_core_objects PROPERTIES
    C_STANDARD 17
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
)

# Bundle the pinned JSON implementation so core and workflow are self-contained.
add_library(nmf_core STATIC
    $<TARGET_OBJECTS:nmf_core_objects>
    "${NMF_YYJSON_DIR}/src/yyjson.c"
)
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

add_library(nmf_workflow STATIC
    src/app/file_workflow.c
    src/artifacts/publication.c
    src/artifacts/manifest.c
    src/regions/ledger.c
    src/verification/snapshot.c
)
add_library(nmf::workflow ALIAS nmf_workflow)
target_link_libraries(nmf_workflow PUBLIC nmf::core)
target_include_directories(nmf_workflow PRIVATE "${NMF_YYJSON_DIR}/src")
target_compile_features(nmf_workflow PRIVATE c_std_17)
set_target_properties(nmf_workflow PROPERTIES POSITION_INDEPENDENT_CODE ON EXPORT_NAME workflow)

# What turns declarations into objects of a host, through the host interface.
add_library(nmf_build STATIC
    src/build/prototypes.c
    src/build/values.c
    src/build/structure.c
    src/build/declare.c
    src/build/lower.c
    src/build/ports.c
    src/build/emit.c
)
add_library(nmf::build ALIAS nmf_build)
target_link_libraries(nmf_build PUBLIC nmf::core)
target_compile_features(nmf_build PRIVATE c_std_17)
set_target_properties(nmf_build PROPERTIES POSITION_INDEPENDENT_CODE ON EXPORT_NAME build)

if(NMF_WITH_LIBNMO)
    find_package(libnmo 0.3 CONFIG REQUIRED COMPONENTS edit OPTIONAL_COMPONENTS engine bb_virtools)
    add_subdirectory(adapters/libnmo)
    add_subdirectory(cli)
endif()

install(TARGETS nmf_core nmf_build nmf_workflow EXPORT NeMoFlowTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
install(FILES include/nmf/core.h include/nmf/host.h include/nmf/workflow.h
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/nmf")
install(FILES LICENSE README.md DESTINATION "${CMAKE_INSTALL_DOCDIR}")
install(FILES deps/yyjson/LICENSE DESTINATION "${CMAKE_INSTALL_DOCDIR}/third-party" RENAME yyjson-LICENSE)

set(nmf_cmake_dir "${CMAKE_INSTALL_LIBDIR}/cmake/NeMoFlow")
install(EXPORT NeMoFlowTargets NAMESPACE nmf:: DESTINATION "${nmf_cmake_dir}")
if(NMF_WITH_LIBNMO)
    install(EXPORT NeMoFlowLibnmoTargets NAMESPACE nmf:: DESTINATION "${nmf_cmake_dir}")
endif()
configure_package_config_file(cmake/NeMoFlowConfig.cmake.in NeMoFlowConfig.cmake
    INSTALL_DESTINATION "${nmf_cmake_dir}")
write_basic_package_version_file(NeMoFlowConfigVersion.cmake COMPATIBILITY SameMinorVersion)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/NeMoFlowConfig.cmake"
              "${CMAKE_CURRENT_BINARY_DIR}/NeMoFlowConfigVersion.cmake"
    DESTINATION "${nmf_cmake_dir}")

if(NMF_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
