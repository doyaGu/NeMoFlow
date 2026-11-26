add_library(nmf_libnmo STATIC
    file_stage.c
    support.c
    sha256.c
    core_bridge.c
    import.c
    storage.c
    structure.c
    host.c
    export.c
    object_snapshot.c
    scene_overlay.c
    pulse_snapshot.c
    raw_topology.c
    raw_source.c
    instances.c
    native_nodes.c
    operations.c
    oracle.c
    compile.c
    artifact.c
    patch.c
    region.c
    region_ledger.c
    batch.c
    region_oracle.c
    anchor_snapshot.c
    reference_snapshot.c
    plan.c
    delta.c
    layout.c
    layout_oracle.c
    schedule.c
)
add_library(nmf::libnmo ALIAS nmf_libnmo)
target_link_libraries(nmf_libnmo PUBLIC nmf::workflow nmf::build nmo::edit)
target_include_directories(nmf_libnmo PRIVATE "${NMF_YYJSON_DIR}/src")
target_compile_features(nmf_libnmo PRIVATE c_std_17)
if(UNIX)
    target_compile_definitions(nmf_libnmo PRIVATE _POSIX_C_SOURCE=200809L)
endif()
set_target_properties(nmf_libnmo PROPERTIES POSITION_INDEPENDENT_CODE ON EXPORT_NAME libnmo)
if(NMF_INSTALL)
    install(TARGETS nmf_libnmo EXPORT NeMoFlowLibnmoTargets
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
    install(FILES "${NMF_SOURCE_ROOT}/include/nmf/libnmo.h"
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/nmf")
endif()
