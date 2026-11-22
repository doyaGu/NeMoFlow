add_executable(nmf_cli main.c command.c library.c)
set_target_properties(nmf_cli PROPERTIES
    OUTPUT_NAME nemoflow
    INSTALL_RPATH_USE_LINK_PATH ON
)
target_link_libraries(nmf_cli PRIVATE nmf::libnmo)
target_compile_features(nmf_cli PRIVATE c_std_17)
target_compile_definitions(nmf_cli PRIVATE NMF_DEFAULT_DATA_DIR="${libnmo_DATA_DIR}"
    NMF_DEFAULT_LIBRARY_DIR="${NMF_DEFAULT_LIBRARY_DIR}" NMF_SOURCE_LIBRARY_DIR="${NMF_LIBRARY_DIR}")
if(NMF_INSTALL)
    install(TARGETS nmf_cli RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
endif()
