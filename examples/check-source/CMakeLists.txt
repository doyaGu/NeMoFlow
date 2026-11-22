cmake_minimum_required(VERSION 3.15)
project(NeMoFlowCheckSource LANGUAGES C)

# Either an installed NeMoFlow, or its source tree built as part of this
# project: -DNMF_SOURCE_DIR=/path/to/NeMoFlow.
set(NMF_SOURCE_DIR "" CACHE PATH "NeMoFlow source tree to build as a subproject")
if(NMF_SOURCE_DIR)
    add_subdirectory("${NMF_SOURCE_DIR}" nemoflow EXCLUDE_FROM_ALL)
else()
    find_package(NeMoFlow CONFIG REQUIRED COMPONENTS core)
endif()

add_executable(check-source main.c)
target_compile_features(check-source PRIVATE c_std_17)
target_link_libraries(check-source PRIVATE nmf::core)
