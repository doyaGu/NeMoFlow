add_executable(nemoflow_cli main.c command.c)
set_target_properties(nemoflow_cli PROPERTIES
    OUTPUT_NAME nemoflow
    INSTALL_RPATH_USE_LINK_PATH ON
)
target_link_libraries(nemoflow_cli PRIVATE nemoflow::libnmo)
target_compile_features(nemoflow_cli PRIVATE c_std_17)
target_compile_definitions(nemoflow_cli PRIVATE NEMOFLOW_DEFAULT_DATA_DIR="${libnmo_DATA_DIR}")
install(TARGETS nemoflow_cli RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
