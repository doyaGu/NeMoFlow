cmake_minimum_required(VERSION 3.15)
project(NeMoFlowCheckSource LANGUAGES C)

find_package(NeMoFlow CONFIG REQUIRED COMPONENTS core)
add_executable(check-source main.c)
target_compile_features(check-source PRIVATE c_std_17)
target_link_libraries(check-source PRIVATE nemoflow::core)
