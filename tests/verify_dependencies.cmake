# Follow quoted include paths, including relative includes that could bypass
# CMake's private include directories. Core uses C standard headers via <...>.
get_filename_component(CORE_ROOT "${CORE_ROOT}" REALPATH)
get_filename_component(YYJSON_ROOT "${YYJSON_ROOT}" REALPATH)
set(c17_headers "assert|complex|ctype|errno|fenv|float|inttypes|iso646|limits|locale|math|setjmp|signal|stdalign|stdarg|stdatomic|stdbool|stddef|stdint|stdio|stdlib|stdnoreturn|string|tgmath|threads|time|uchar|wchar|wctype")
file(GLOB_RECURSE sources "${CORE_ROOT}/src/*.c" "${CORE_ROOT}/src/*.h"
                          "${CORE_ROOT}/include/*.h")
set(adapter_headers
    "${CORE_ROOT}/include/nmf/libnmo.h"
    "${CORE_ROOT}/include/nmf/libnmo_engine.h"
)
list(REMOVE_ITEM sources ${adapter_headers})
foreach(source IN LISTS sources)
    get_filename_component(directory "${source}" DIRECTORY)
    file(STRINGS "${source}" includes REGEX "^[ \t]*#[ \t]*include[ \t]*[\"<]")
    foreach(line IN LISTS includes)
        if(line MATCHES "\"([^\"]+)\"")
            set(header "${CMAKE_MATCH_1}")
            unset(resolved)
            foreach(search IN ITEMS "${directory}" "${CORE_ROOT}/include" "${YYJSON_ROOT}")
                if(EXISTS "${search}/${header}")
                    get_filename_component(resolved "${search}/${header}" REALPATH)
                    break()
                endif()
            endforeach()
            string(FIND "${resolved}" "${CORE_ROOT}/src/" source_header)
            string(FIND "${resolved}" "${CORE_ROOT}/include/" public_header)
            list(FIND adapter_headers "${resolved}" is_adapter_header)
            if(NOT is_adapter_header EQUAL -1 OR
               (NOT source_header EQUAL 0 AND NOT public_header EQUAL 0 AND
                NOT resolved STREQUAL "${YYJSON_ROOT}/yyjson.h" AND
                NOT resolved STREQUAL "${YYJSON_ROOT}/yyjson.c"))
                message(FATAL_ERROR "Forbidden core include in ${source}: ${header}")
            endif()
            # yyjson only under NeMoFlow's names, through one header.
            if(header MATCHES "yyjson\\.[ch]$" AND NOT source MATCHES "/src/model/json\\.[ch]$")
                message(FATAL_ERROR "yyjson included other than through src/model/json.h in ${source}")
            endif()
        # Darwin declares per-thread libc locale functions here, not in <locale.h>.
        # Keep that platform detail in the numeric conversion implementation.
        elseif(source MATCHES "/src/model/number\\.c$" AND line MATCHES "<xlocale\\.h>")
            continue()
        elseif(NOT line MATCHES "<(${c17_headers})\\.h>")
            message(FATAL_ERROR "Non-standard core include in ${source}: ${line}")
        endif()
    endforeach()
endforeach()
