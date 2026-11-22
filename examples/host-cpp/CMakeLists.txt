cmake_minimum_required(VERSION 3.15)
project(NeMoFlowHostCpp LANGUAGES C CXX)

# Either an installed NeMoFlow, or its source tree built as part of this
# project: -DNMF_SOURCE_DIR=/path/to/NeMoFlow.
set(NMF_SOURCE_DIR "" CACHE PATH "NeMoFlow source tree to build as a subproject")
if(NMF_SOURCE_DIR)
    add_subdirectory("${NMF_SOURCE_DIR}" nemoflow EXCLUDE_FROM_ALL)
else()
    find_package(NeMoFlow CONFIG REQUIRED COMPONENTS core build)
endif()

add_executable(host-cpp main.cpp)
target_compile_features(host-cpp PRIVATE cxx_std_17)
target_link_libraries(host-cpp PRIVATE nmf::build)
