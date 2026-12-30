# Each stage fans out twice. Equal-priority insertion drains the first
# branch before the second reaches the same downstream node.
function(relay_budget_body out levels entry exit)
    set(body "    node Stage0: Nop;\n    ${entry} -> Stage0.in[0];\n")
    foreach(i RANGE 1 ${levels})
        math(EXPR previous "${i} - 1")
        string(APPEND body
            "    node Left${i}: Nop; node Right${i}: Nop; node Stage${i}: Nop;\n"
            "    Stage${previous}.out[0] -> Left${i}.in[0];\n"
            "    Stage${previous}.out[0] -> Right${i}.in[0];\n"
            "    Left${i}.out[0] -> Stage${i}.in[0];\n"
            "    Right${i}.out[0] -> Stage${i}.in[0];\n")
    endforeach()
    string(APPEND body "    Stage${levels}.out[0] -> ${exit};\n")
    set(${out} "${body}" PARENT_SCOPE)
endfunction()
