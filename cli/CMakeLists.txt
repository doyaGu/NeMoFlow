add_library(nemoflow_cli_commands STATIC command.c)
target_link_libraries(nemoflow_cli_commands PUBLIC nemoflow::libnmo)
target_include_directories(nemoflow_cli_commands INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(nemoflow_cli_commands PRIVATE c_std_17)

add_executable(nemoflow_cli main.c)
set_target_properties(nemoflow_cli PROPERTIES
    OUTPUT_NAME nemoflow
    INSTALL_RPATH_USE_LINK_PATH ON
)
target_link_libraries(nemoflow_cli PRIVATE nemoflow_cli_commands)
target_compile_features(nemoflow_cli PRIVATE c_std_17)
target_compile_definitions(nemoflow_cli PRIVATE NEMOFLOW_DEFAULT_DATA_DIR="${libnmo_DATA_DIR}")
install(TARGETS nemoflow_cli RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
