add_executable(nmf_cli main.c command.c library.c)
set_target_properties(nmf_cli PROPERTIES
    OUTPUT_NAME nemoflow
    INSTALL_RPATH_USE_LINK_PATH ON
)
target_link_libraries(nmf_cli PRIVATE nmf::libnmo)
target_compile_features(nmf_cli PRIVATE c_std_17)
# The libraries NeMoFlow comes with, which decompile imports when it is told
# of none. The standard declaration is around every source already.
file(GLOB nmf_bundled_files CONFIGURE_DEPENDS "${NMF_LIBRARY_DIR}/*.nmf")
set(nmf_bundled_libraries "")
foreach(file IN LISTS nmf_bundled_files)
    get_filename_component(name "${file}" NAME_WE)
    if(NOT name STREQUAL "standard")
        list(APPEND nmf_bundled_libraries "${name}")
    endif()
endforeach()
list(SORT nmf_bundled_libraries)
string(REPLACE ";" "," nmf_bundled_libraries "${nmf_bundled_libraries}")
target_compile_definitions(nmf_cli PRIVATE NMF_DEFAULT_DATA_DIR="${libnmo_DATA_DIR}"
    NMF_DEFAULT_LIBRARY_DIR="${NMF_DEFAULT_LIBRARY_DIR}" NMF_SOURCE_LIBRARY_DIR="${NMF_LIBRARY_DIR}"
    NMF_BUNDLED_LIBRARIES="${nmf_bundled_libraries}")
if(NMF_BUILD_UNITS AND NOT NMF_MODULE_SUITE)
    set_target_properties(nmf_cli PROPERTIES OUTPUT_NAME nemoflow-unit-native)
    return()
endif()
add_executable(nmf_evidence_probe ../tools/evidence_probe.c)
target_include_directories(nmf_evidence_probe PRIVATE "${NMF_SOURCE_ROOT}" "${NMF_YYJSON_DIR}/src")
target_compile_features(nmf_evidence_probe PRIVATE c_std_17)
if(TARGET nmf::libnmo_engine AND TARGET nmo::bb_virtools)
    target_link_libraries(nmf_evidence_probe PRIVATE nmf::libnmo_engine nmo::bb_virtools ${CMAKE_DL_LIBS})
    target_compile_definitions(nmf_evidence_probe PRIVATE NMF_EVIDENCE_ENGINE)
else()
    target_link_libraries(nmf_evidence_probe PRIVATE nmf::libnmo ${CMAKE_DL_LIBS})
endif()

if(NMF_INSTALL)
    install(TARGETS nmf_cli RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
endif()
