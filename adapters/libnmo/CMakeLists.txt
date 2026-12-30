find_package(ZLIB REQUIRED)
add_library(nmf_libnmo STATIC
    document_records.c
    document_edit.c
    document_compile.c
    fs.c
    file_stage.c
    support.c
    core_bridge.c
    storage.c
    structure.c
    host.c
    export.c
    view.c
    text_encoding.c
    lift.c
    lift_control.c
    lift_events.c
    object_snapshot.c
    object_build.c
    object_export.c
    object_overlay.c
    scene_overlay.c
    pulse_snapshot.c
    raw_topology.c
    constant_pins.c
    type_names.c
    instances.c
    native_nodes.c
    operations.c
    oracle.c
    compile.c
    package.c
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
    layout_projection.c
    layout_oracle.c
    schedule.c
    data_cycles.c
    control_cycles.c
    runtime_proto.c
)
add_library(nmf::libnmo ALIAS nmf_libnmo)
target_link_libraries(nmf_libnmo PUBLIC nmf::files nmf::build nmf::runtime nmo::edit PRIVATE ZLIB::ZLIB)
# Views read legacy text in a named encoding through iconv; Windows has its
# code pages instead.
if(NOT WIN32)
    find_package(Iconv REQUIRED)
    target_link_libraries(nmf_libnmo PRIVATE Iconv::Iconv)
endif()
# The adapter reaches the libraries' internal headers as "src/<area>/<file>.h"
# (tests/verify_adapter_includes.cmake lists the areas it may use).
target_include_directories(nmf_libnmo PRIVATE "${NMF_SOURCE_ROOT}" "${NMF_YYJSON_DIR}/src")
target_compile_features(nmf_libnmo PRIVATE c_std_17)
if(UNIX)
    target_compile_definitions(nmf_libnmo PRIVATE _POSIX_C_SOURCE=200809L)
endif()
set_target_properties(nmf_libnmo PROPERTIES POSITION_INDEPENDENT_CODE ON EXPORT_NAME libnmo)

if(TARGET nmo::engine)
    add_library(nmf_libnmo_engine STATIC runtime.c)
    add_library(nmf::libnmo_engine ALIAS nmf_libnmo_engine)
    target_link_libraries(nmf_libnmo_engine PUBLIC nmf::libnmo nmf::runtime nmo::engine)
    target_include_directories(nmf_libnmo_engine PRIVATE "${NMF_SOURCE_ROOT}")
    target_compile_features(nmf_libnmo_engine PRIVATE c_std_17)
    set_target_properties(nmf_libnmo_engine PROPERTIES POSITION_INDEPENDENT_CODE ON
                                                       EXPORT_NAME libnmo_engine)
endif()
if(NMF_INSTALL)
    install(TARGETS nmf_libnmo EXPORT NeMoFlowLibnmoTargets
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
    install(FILES "${NMF_SOURCE_ROOT}/include/nmf/libnmo.h"
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/nmf")
    if(TARGET nmf_libnmo_engine)
        install(TARGETS nmf_libnmo_engine EXPORT NeMoFlowLibnmoEngineTargets
            ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
        install(FILES "${NMF_SOURCE_ROOT}/include/nmf/libnmo_engine.h"
            DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/nmf")
    endif()
endif()
