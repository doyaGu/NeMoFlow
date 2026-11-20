add_library(nemoflow_libnmo STATIC
    file_stage.c
    nemoflow_support.c
    nemoflow_sha256.c
    nemoflow_core_bridge.c
    nemoflow_import.c
    nemoflow_native_rtl.c
    nemoflow_storage.c
    nemoflow_native.c
    nemoflow_structure.c
    nemoflow_export.c
    nemoflow_oracle.c
    nemoflow_compile.c
    nemoflow_artifact.c
    nemoflow_patch.c
    nemoflow_region.c
    nemoflow_catalog.c
    nemoflow_batch.c
    nemoflow_region_oracle.c
    nemoflow_plan.c
    nemoflow_delta.c
    nemoflow_layout.c
    nemoflow_layout_oracle.c
    nemoflow_schedule.c
)
add_library(nemoflow::libnmo ALIAS nemoflow_libnmo)
target_link_libraries(nemoflow_libnmo PUBLIC nemoflow::workflow nmo::edit)
target_include_directories(nemoflow_libnmo PRIVATE "${NEMOFLOW_YYJSON_DIR}/src")
target_compile_features(nemoflow_libnmo PRIVATE c_std_17)
if(UNIX)
    target_compile_definitions(nemoflow_libnmo PRIVATE _POSIX_C_SOURCE=200809L)
endif()
set_target_properties(nemoflow_libnmo PROPERTIES POSITION_INDEPENDENT_CODE ON EXPORT_NAME libnmo)
install(TARGETS nemoflow_libnmo EXPORT NemoFlowLibnmoTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
install(FILES "${NEMOFLOW_SOURCE_ROOT}/include/nemoflow/libnmo.h"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/nemoflow")
