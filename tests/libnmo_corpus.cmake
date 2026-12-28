# The tracked files include individual snippets extracted from larger tests.
# Preserve the isolated frontend/golden checks. Only the libnmo drivers get
# companion declarations, from the corresponding actual examples.
set(samples "${CMAKE_CURRENT_SOURCE_DIR}/corpus")
set(hosts "${CMAKE_CURRENT_BINARY_DIR}/corpus-hosts")
file(MAKE_DIRECTORY "${hosts}")
file(STRINGS "${CMAKE_CURRENT_BINARY_DIR}/corpus-tracked.list" inputs)

function(read_sample name result)
    set(path "${samples}/${name}.nmf")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
    file(READ "${path}" content)
    set(${result} "${content}" PARENT_SCOPE)
endfunction()

function(pair_sample entry dependency)
    read_sample("${entry}" body)
    read_sample("${dependency}" definitions)
    string(FIND "${definitions}" "overlay " end)
    if(NOT end EQUAL -1)
        string(SUBSTRING "${definitions}" 0 ${end} definitions)
    endif()
    file(WRITE "${hosts}/${entry}.nmf" "${definitions}\n${body}")
    list(FIND inputs "${samples}/${entry}.nmf" index)
    if(index EQUAL -1)
        message(FATAL_ERROR "Missing corpus entry ${entry}")
    endif()
    list(REMOVE_AT inputs ${index})
    list(INSERT inputs ${index} "${hosts}/${entry}.nmf")
    set(inputs "${inputs}" PARENT_SCOPE)
endfunction()

pair_sample(cli-patch-002 cli-patch-001)
pair_sample(cli-patch-003 scratch-050)
pair_sample(design-003 design-002)
pair_sample(native-sync-001 native-sync-000)
pair_sample(native-sync-005 native-sync-004)
list(JOIN inputs "\n" lines)
file(WRITE "${hosts}/all.list" "${lines}\n")

file(WRITE "${hosts}/recipients.nmf" [=[
script Receivers {
    in Start; in Stop; out Local; out First; out Second;
    lifecycle(start: Start, stop: Stop);
    fsm Listen(initial: Owner) {
        state Owner { on message("Ping") as here { emit Local; goto A; } }
        state A { on message("Ping", target: object("Other")) as there { emit First; goto B; } }
        state B { on message("Ping", target: object("Another")) as third { emit Second; goto Owner; } }
    }
}
]=])
read_sample(scratch-075 check)
string(REPLACE "NemoFlow Check Int" "NeMoFlow Check Int" check "${check}")
file(WRITE "${hosts}/catalog-check.nmf" "${check}")
file(WRITE "${hosts}/variants.list" "${hosts}/catalog-check.nmf\n${hosts}/recipients.nmf\n")
# Also compare deliberately reversed and simultaneous delivery sequences.
file(READ "${message_list}" message_scenarios)
file(APPEND "${hosts}/variants.list" "${message_scenarios}")

# Only the required positive cases go to the dual runtime. The inline tests
# check all rows including rejections and require an exact ordered inventory.
set(inventory "${CMAKE_CURRENT_SOURCE_DIR}/libnmo-corpus.tsv")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${inventory}")
file(READ "${inventory}" table)
# The free-text explanation may contain CMake list delimiters.
string(REGEX MATCHALL "[a-zA-Z0-9_-]+\t(run|lower|open)\t[^\t\n]+\t[^\t\n]+\t[a-z-]+\t" rows "${table}")
set(runs "")
set(structural "")
set(host_checks "")
set(plugin_inputs "")
set(declarations "")
set(anchored "")
set(passive "")
set(expected_controls accept-block-closed accept-block-identity-declaration-hides-extern
                      accept-block-identity-let)
foreach(input IN LISTS inputs)
    get_filename_component(stem "${input}" NAME_WE)
    list(POP_FRONT rows row)
    if(NOT row MATCHES "^${stem}\t")
        message(FATAL_ERROR "Corpus inventory out of date at ${stem}")
    endif()
    if(row MATCHES "\tlower\t|\tcompleted\t")
        list(APPEND expected_controls "${stem}")
    endif()
    if(row MATCHES "\trun\t")
        string(APPEND runs "${input}\n")
    elseif(row MATCHES "\t(structure|structural-fragment)\t")
        list(APPEND structural "${stem}")
    elseif(row MATCHES "\tpassive\t")
        list(APPEND passive "${stem}")
    elseif(row MATCHES "\tno-model\t.*\t(reject|plugin|anchor-reject|rebound|recovered|declaration)\t")
        list(APPEND host_checks "${stem}")
        if(row MATCHES "\tplugin\t")
            list(APPEND plugin_inputs "${stem}")
        elseif(row MATCHES "\tdeclaration\t")
            list(APPEND declarations "${stem}")
        elseif(row MATCHES "\t(anchor-reject|rebound|recovered)\t")
            list(APPEND anchored "${stem}")
        endif()
    endif()
endforeach()
if(rows)
    message(FATAL_ERROR "Unexpected rows in ${inventory}")
endif()
file(WRITE "${hosts}/runs.list" "${runs}")
