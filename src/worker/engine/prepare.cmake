# Apply host-specific changes to build copies only. Preserve timestamps on
# unchanged outputs so configuring again doesn't recompile the worker.
function(qwen_prepare root destination patch_file)
    find_program(PATCH_PROGRAM patch REQUIRED)
    set(work "${CMAKE_CURRENT_BINARY_DIR}/prepare")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${patch_file}")
    foreach(rel IN LISTS ARGN)
        configure_file("${root}/${rel}" "${work}/${rel}" COPYONLY)
    endforeach()
    execute_process(COMMAND "${PATCH_PROGRAM}" --batch --forward --fuzz=0 -p1 -i "${patch_file}"
        WORKING_DIRECTORY "${work}" RESULT_VARIABLE status OUTPUT_VARIABLE log ERROR_VARIABLE errors)
    if(NOT status EQUAL 0)
        message(FATAL_ERROR "Check the qwen-intel-arc submodule pin and ${patch_file}.\n${log}${errors}")
    endif()
    foreach(rel IN LISTS ARGN)
        configure_file("${work}/${rel}" "${destination}/${rel}" COPYONLY)
    endforeach()
endfunction()
