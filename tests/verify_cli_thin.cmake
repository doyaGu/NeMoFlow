# Keep cli/ a thin shell over public nmf::libnmo and nmf::core headers.
# The CLI may initialize nmo_context_t in main.c, but must not include
# libnmo document/io/txn/platform/repository headers or NeMoFlow internals.
get_filename_component(CLI_ROOT "${CLI_ROOT}" REALPATH)
set(c17_headers "assert|complex|ctype|errno|fenv|float|inttypes|iso646|limits|locale|math|setjmp|signal|stdalign|stdarg|stdatomic|stdbool|stddef|stdint|stdio|stdlib|stdnoreturn|string|tgmath|threads|time|uchar|wchar|wctype")
file(GLOB_RECURSE sources "${CLI_ROOT}/*.c" "${CLI_ROOT}/*.h")
foreach(source IN LISTS sources)
    file(STRINGS "${source}" includes REGEX "^[ \t]*#[ \t]*include[ \t]*[\"<]")
    foreach(line IN LISTS includes)
        if(line MATCHES "\"([^\"]+)\"")
            set(header "${CMAKE_MATCH_1}")
            if(header STREQUAL "command.h" OR header STREQUAL "output.h" OR
               header MATCHES "^nmf/[a-z_]+\\.h$" OR
               (source MATCHES "/main\\.c$" AND header STREQUAL "object/nmo_context.h"))
                continue()
            endif()
            message(FATAL_ERROR "Forbidden CLI include in ${source}: ${header}")
        elseif(NOT line MATCHES "<(${c17_headers})\\.h>" AND
               NOT (source MATCHES "/output\\.h$" AND line MATCHES "<(fcntl|io)\\.h>"))
            message(FATAL_ERROR "Non-standard CLI include in ${source}: ${line}")
        endif()
    endforeach()
endforeach()
