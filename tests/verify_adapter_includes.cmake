# Keep each adapter's reach into the libraries explicit. An adapter includes
# public headers as "nmf/<file>.h" and internal ones only as
# "src/<area>/<file>.h", from the areas, or the single headers, listed for it
# here; no include climbs out of the adapter with "../". Anything else quoted
# is the adapter's own header or its host's.
get_filename_component(CORE_ROOT "${CORE_ROOT}" REALPATH)

# libnmo drives the file workflow: it builds structures, plans and checks
# managed regions, lifts saved graphs and stages files.
set(libnmo_areas model language documents build regions files verification decompile artifacts)
set(libnmo_headers behavior/steps.h behavior/clock.h behavior/float32.h)
# CK2 is a host only: the public interface is all it uses.
set(ck2_areas "")
set(ck2_headers "")

foreach(adapter IN ITEMS libnmo ck2)
    file(GLOB_RECURSE sources "${CORE_ROOT}/adapters/${adapter}/*.c" "${CORE_ROOT}/adapters/${adapter}/*.h"
                              "${CORE_ROOT}/adapters/${adapter}/*.inc" "${CORE_ROOT}/adapters/${adapter}/*.cpp")
    foreach(source IN LISTS sources)
        file(STRINGS "${source}" includes REGEX "^[ \t]*#[ \t]*include[ \t]*\"")
        foreach(line IN LISTS includes)
            if(NOT line MATCHES "\"([^\"]+)\"")
                continue()
            endif()
            set(header "${CMAKE_MATCH_1}")
            if(header MATCHES "(^|/)\\.\\./")
                message(FATAL_ERROR "Relative include out of the adapter in ${source}: ${header}")
            elseif(header MATCHES "^nmf/")
                if(NOT EXISTS "${CORE_ROOT}/include/${header}")
                    message(FATAL_ERROR "No public header ${header}, included in ${source}")
                endif()
            elseif(header MATCHES "^src/(([^/]+)/[^/]+)$")
                set(path "${CMAKE_MATCH_1}")
                set(area "${CMAKE_MATCH_2}")
                list(FIND ${adapter}_areas "${area}" area_allowed)
                list(FIND ${adapter}_headers "${path}" header_allowed)
                if(area_allowed EQUAL -1 AND header_allowed EQUAL -1)
                    message(FATAL_ERROR "The ${adapter} adapter may not include ${header} (${source}); "
                                        "list it in verify_adapter_includes.cmake if it has to")
                endif()
                if(NOT EXISTS "${CORE_ROOT}/${header}")
                    message(FATAL_ERROR "No internal header ${header}, included in ${source}")
                endif()
            elseif(header MATCHES "^src/")
                message(FATAL_ERROR "Internal include outside an area in ${source}: ${header}")
            endif()
        endforeach()
    endforeach()
endforeach()
