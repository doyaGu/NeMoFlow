function(run_cmake)
    execute_process(COMMAND "${CMAKE_COMMAND}" ${ARGV} RESULT_VARIABLE result)
    if(NOT result STREQUAL "0")
        message(FATAL_ERROR "CMake failed (${result}): ${ARGV}")
    endif()
endfunction()

set(config_args)
if(CONFIG)
    list(APPEND config_args --config "${CONFIG}")
endif()
set(generator_args -G "${GENERATOR}")
if(GENERATOR_PLATFORM)
    list(APPEND generator_args -A "${GENERATOR_PLATFORM}")
endif()
if(GENERATOR_TOOLSET)
    list(APPEND generator_args -T "${GENERATOR_TOOLSET}")
endif()

run_cmake(--install "${BUILD_DIR}" --prefix "${SCRATCH}/prefix" ${config_args})
file(MAKE_DIRECTORY "${SCRATCH}/consumer")
file(WRITE "${SCRATCH}/consumer/CMakeLists.txt" [=[
cmake_minimum_required(VERSION 3.15)
project(InstalledNeMoFlowEngine LANGUAGES C)

find_package(NeMoFlow CONFIG REQUIRED COMPONENTS libnmo)
if(TARGET nmf::libnmo_engine)
    message(FATAL_ERROR "The file adapter pulled in the engine adapter")
endif()

find_package(NeMoFlow CONFIG REQUIRED COMPONENTS libnmo_engine)
add_executable(consumer main.c)
target_link_libraries(consumer PRIVATE nmf::libnmo_engine)
]=])
file(WRITE "${SCRATCH}/consumer/main.c" [=[
#include <nmf/libnmo_engine.h>

int main(void)
{
    nmf_libnmo_runtime_t *runtime = 0;
    return nmf_libnmo_runtime_create(0, &runtime) == NMO_ERR_INVALID_ARGUMENT ? 0 : 1;
}
]=])

run_cmake(-S "${SCRATCH}/consumer" -B "${SCRATCH}/build" ${generator_args}
    "-DCMAKE_BUILD_TYPE=${CONFIG}"
    "-DCMAKE_C_COMPILER=${COMPILER}" "-DCMAKE_C_COMPILER_LAUNCHER=${LAUNCHER}"
    "-DCMAKE_C_FLAGS=${C_FLAGS}"
    "-DCMAKE_PREFIX_PATH=${SCRATCH}/prefix" "-Dlibnmo_DIR=${LIBNMO_DIR}")
run_cmake(--build "${SCRATCH}/build" ${config_args})
