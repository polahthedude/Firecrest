# Makes a PC build of the game record its OpenGL calls (trace_gl.cpp in place of src/gfx/gl.cpp). Brought in by
# -DCMAKE_PROJECT_Falcon_INCLUDE=<this file>, so the game's own CMakeLists.txt stays as it is: build_trace_pc.ps1.
cmake_language(DEFER CALL falcon_use_trace)
set(FALCON_TRACE_DIR ${CMAKE_CURRENT_LIST_DIR})
function(falcon_use_trace)
    get_target_property(sources falcon_base SOURCES)
    list(REMOVE_ITEM sources src/gfx/gl.cpp)
    set_property(TARGET falcon_base PROPERTY SOURCES ${sources} ${FALCON_TRACE_DIR}/trace_gl.cpp)
endfunction()
