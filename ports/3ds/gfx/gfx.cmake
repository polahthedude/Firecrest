# The game's graphics on the 3DS: included by ports/3ds/CMakeLists.txt, which has made the target falcon_3ds_game (or another name in
# FALCON_3DS_TARGET: CMakeLists.txt here).
if(NOT DEFINED FALCON_3DS_TARGET)
    set(FALCON_3DS_TARGET falcon_3ds_game)
endif()
foreach(shader basic world cube)
    ctr_add_shader_library(${shader}_shader OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/${shader}.shbin ${CMAKE_CURRENT_LIST_DIR}/${shader}.v.pica)
endforeach()
dkp_add_embedded_binary_library(falcon_3ds_shaders basic_shader world_shader cube_shader)
target_sources(${FALCON_3DS_TARGET} PRIVATE ${CMAKE_CURRENT_LIST_DIR}/c3d_gl.cpp)
target_link_options(${FALCON_3DS_TARGET} PRIVATE -Wl,--wrap=svcMapMemoryBlock)  # (c3d_gl.cpp: a GPU that does not answer)
set_source_files_properties(${CMAKE_CURRENT_LIST_DIR}/c3d_gl.cpp PROPERTIES COMPILE_OPTIONS "-O2")  # (every draw goes through it)
target_link_libraries(${FALCON_3DS_TARGET} PRIVATE falcon_3ds_shaders citro3d ctru m)
