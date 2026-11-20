cmake_minimum_required(VERSION 3.15)

project(NemoFlow VERSION 0.1.0 LANGUAGES C)

set(NEMOFLOW_SOURCE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    include(CTest)
endif()

set(_nemoflow_adapter_default OFF)
if(TARGET nmo::edit)
    set(_nemoflow_adapter_default ON)
endif()
option(NEMOFLOW_WITH_LIBNMO "Build the Virtools file adapter and nemoflow CLI" ${_nemoflow_adapter_default})
option(NEMOFLOW_BUILD_TESTS "Build NemoFlow tests" ${BUILD_TESTING})
set(NEMOFLOW_YYJSON_DIR "${CMAKE_CURRENT_SOURCE_DIR}/deps/yyjson")
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
set(nemoflow_public_include "${CMAKE_CURRENT_SOURCE_DIR}/include")

add_library(nemoflow_core_objects OBJECT
    src/core.c
    src/language/syntax.c
    src/language/imports.c
    src/language/expand.c
    src/language/rtl.c
    src/model/support.c
    src/model/sha256.c
    src/synthesis/native_rtl.c
    src/verification/bounds.c
    src/verification/effects.c
)
target_include_directories(nemoflow_core_objects PRIVATE
    "${nemoflow_public_include}"
    "${NEMOFLOW_YYJSON_DIR}/src"
)
set_target_properties(nemoflow_core_objects PROPERTIES
    C_STANDARD 17
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
)

# Bundle the pinned JSON implementation so core and workflow are self-contained.
add_library(nemoflow_core STATIC
    $<TARGET_OBJECTS:nemoflow_core_objects>
    "${NEMOFLOW_YYJSON_DIR}/src/yyjson.c"
)
add_library(nemoflow::core ALIAS nemoflow_core)
target_include_directories(nemoflow_core PUBLIC
    $<BUILD_INTERFACE:${nemoflow_public_include}>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE
    "${NEMOFLOW_YYJSON_DIR}/src"
)
set_target_properties(nemoflow_core PROPERTIES POSITION_INDEPENDENT_CODE ON EXPORT_NAME core)
if(UNIX)
    target_link_libraries(nemoflow_core PUBLIC m)
endif()

add_library(nemoflow_workflow STATIC
    src/app/file_workflow.c
    src/artifacts/publication.c
    src/artifacts/manifest.c
    src/regions/ledger.c
    src/verification/snapshot.c
)
add_library(nemoflow::workflow ALIAS nemoflow_workflow)
target_link_libraries(nemoflow_workflow PUBLIC nemoflow::core)
target_include_directories(nemoflow_workflow PRIVATE "${NEMOFLOW_YYJSON_DIR}/src")
target_compile_features(nemoflow_workflow PRIVATE c_std_17)
set_target_properties(nemoflow_workflow PROPERTIES POSITION_INDEPENDENT_CODE ON EXPORT_NAME workflow)

if(NEMOFLOW_WITH_LIBNMO)
    if(NOT TARGET nmo::edit)
        find_package(libnmo 0.3 CONFIG REQUIRED)
        include(CheckCSourceCompiles)
        include(CMakePushCheckState)
        cmake_push_check_state(RESET)
        set(CMAKE_REQUIRED_LIBRARIES nmo::edit)
        unset(NEMOFLOW_LIBNMO_EDIT_API CACHE)
        check_c_source_compiles([=[
            #include "edit/nmo_behavior_execute.h"
            #include "edit/nmo_script_edit.h"
            #include "io/nmo_artifact_fs.h"
            #include "session/nmo_serializer.h"
            int main(void) {
                (void)sizeof(((nmo_script_edit_add_node_options_t *)0)->exact_structure);
                (void)sizeof(((nmo_save_options_t *)0)->new_object_file_ids);
                (void)NMO_SAVE_EDIT_DELTA;
                (void)NMO_SCRIPT_EDIT_PARAM_TARGET;
                (void)nmo_platform_ticks();
                return (int)nmo_behavior_execute_new(NULL, NULL, NULL, NULL, NULL);
            }
        ]=] NEMOFLOW_LIBNMO_EDIT_API)
        cmake_pop_check_state()
        if(NOT NEMOFLOW_LIBNMO_EDIT_API)
            message(FATAL_ERROR
                "The NemoFlow file adapter requires a libnmo 0.3 development installation "
                "with artifact filesystem, new-document editing, and edit-delta APIs. "
                "Set CMAKE_PREFIX_PATH to that installation, or configure with "
                "-DNEMOFLOW_WITH_LIBNMO=OFF for the core and workflow libraries.")
        endif()
    endif()
    add_subdirectory(adapters/libnmo)
    add_subdirectory(cli)
endif()

install(TARGETS nemoflow_core nemoflow_workflow EXPORT NemoFlowTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
install(FILES include/nemoflow/core.h include/nemoflow/workflow.h
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/nemoflow")
install(FILES LICENSE README.md DESTINATION "${CMAKE_INSTALL_DOCDIR}")
install(FILES deps/yyjson/LICENSE DESTINATION "${CMAKE_INSTALL_DOCDIR}/third-party" RENAME yyjson-LICENSE)

set(nemoflow_cmake_dir "${CMAKE_INSTALL_LIBDIR}/cmake/NemoFlow")
install(EXPORT NemoFlowTargets NAMESPACE nemoflow:: DESTINATION "${nemoflow_cmake_dir}")
configure_package_config_file(cmake/NemoFlowConfig.cmake.in NemoFlowConfig.cmake
    INSTALL_DESTINATION "${nemoflow_cmake_dir}")
write_basic_package_version_file(NemoFlowConfigVersion.cmake COMPATIBILITY SameMinorVersion)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/NemoFlowConfig.cmake"
              "${CMAKE_CURRENT_BINARY_DIR}/NemoFlowConfigVersion.cmake"
    DESTINATION "${nemoflow_cmake_dir}")

if(NEMOFLOW_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
