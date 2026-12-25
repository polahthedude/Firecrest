# Tests of the 3DS's sound and network by themselves (test/). The game gets both through io.cmake and does not use this file.
#   node ports/3ds/io/test/run.mjs      (builds them and runs them in an Azahar of their own)
cmake_minimum_required(VERSION 3.20)
project(falcon_3ds_io CXX C)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../..)
set(FALCON_DEPS ${ROOT}/build/_deps CACHE PATH "the headers the PC build fetched")

# (ports/3ds/CMakeLists.txt says why)
add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:-U__INT32_TYPE__;-D__INT32_TYPE__=int;-U__UINT32_TYPE__;-D__UINT32_TYPE__=unsigned int>"
    "$<$<COMPILE_LANGUAGE:CXX>:-U__INT_LEAST32_TYPE__;-D__INT_LEAST32_TYPE__=int;-U__UINT_LEAST32_TYPE__;-D__UINT_LEAST32_TYPE__=unsigned int>")

include(io.cmake)

function(io_test name)
    add_executable(${name} test/${name}.cpp ../heaps.cpp ../thread_exit.cpp ${ARGN})
    target_include_directories(${name} PRIVATE ${ROOT}/include ${FALCON_DEPS}/nlohmann_json-src/include ${FALCON_DEPS}/stb_image-src
        ${FALCON_DEPS}/stb_image_write-src ${FALCON_DEPS}/stb_vorbis-src test/stub)
    target_compile_definitions(${name} PRIVATE FALCON_IO_TEST)
    target_compile_options(${name} PRIVATE -O2 -Wall -Wextra -Wno-psabi -ffunction-sections -fdata-sections)
    target_link_options(${name} PRIVATE -Wl,--gc-sections -Wl,--wrap=__syscall_thread_create)
    falcon_3ds_add_io(${name})
    ctr_generate_smdh(OUTPUT ${name}.smdh NAME "Firecrest ${name}" DESCRIPTION "A test" AUTHOR "Firecrest, based on Falcon")
    ctr_create_3dsx(${name} SMDH ${name}.smdh)
endfunction()

io_test(audio_test ${ROOT}/src/audio/audio_engine.cpp ${ROOT}/src/audio/ogg.cpp ${ROOT}/src/audio/vorbis_impl.c)
io_test(net_test ${ROOT}/src/net/connection.cpp ${ROOT}/src/net/server_pinger.cpp ${ROOT}/src/platform/tls_http.cpp
    ${ROOT}/src/assets/image.cpp ${ROOT}/src/text/styled_text.cpp ${ROOT}/src/util/base64.cpp ${ROOT}/src/util/server_address.cpp)
# (until the sources know the 3DS as a console: its shared HTTP without the PC's TLS)
set_source_files_properties(${ROOT}/src/platform/tls_http.cpp PROPERTIES COMPILE_DEFINITIONS __wii__)
