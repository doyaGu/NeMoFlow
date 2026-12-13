# Keep topology and name assertions independent of editor geometry. The
# layout fixture separately checks the actual rectangles and their replay.
set(EDITOR_RECTANGLE_PREFIX "@\\[layout: \\{[^}\n]*\\}\\] ")
function(without_editor_rectangles out source)
    string(REGEX REPLACE "${EDITOR_RECTANGLE_PREFIX}" "" projected "${source}")
    set(${out} "${projected}" PARENT_SCOPE)
endfunction()
