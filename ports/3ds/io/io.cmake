# The 3DS's sound and network, for the program that includes this. ports/3ds/CMakeLists.txt makes falcon_3ds_game and then includes this file, which
# adds everything to it: that is all it takes. The tests (CMakeLists.txt here) call falcon_3ds_add_io for their own programs.
#
# In place of the Wii's: shim/miniaudio.h -> ports/wii/shim/miniaudio.h, net_3ds.cpp -> net_wii.cpp, crypto_3ds.cpp -> crypto_wii.cpp.
# The program itself brings ports/3ds/thread_exit.cpp, and leaves out src/net/crypto.cpp's and src/platform/tls_http.cpp's own code (FALCON_CONSOLE).
set(FALCON_IO_DIR ${CMAKE_CURRENT_LIST_DIR})
set(FALCON_MBEDTLS_DIR ${FALCON_IO_DIR}/../../../build-wii/third_party/mbedtls-3.6.8 CACHE PATH "mbedTLS 3.6 source folder")

# The trusted certificates, out of the Wii's source: one list for both consoles.
set(FALCON_ROOTS_FROM ${FALCON_IO_DIR}/../../wii/net_wii.cpp)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${FALCON_ROOTS_FROM})
file(READ ${FALCON_ROOTS_FROM} FALCON_ROOTS_TEXT)
string(REGEX MATCH "const char kRoots\\[\\] =[^;]*;" FALCON_ROOTS "${FALCON_ROOTS_TEXT}")
if(NOT FALCON_ROOTS MATCHES "END CERTIFICATE")
    message(FATAL_ERROR "no kRoots in ${FALCON_ROOTS_FROM}")
endif()
file(CONFIGURE OUTPUT ${CMAKE_BINARY_DIR}/io_generated/roots.inc CONTENT "@FALCON_ROOTS@\n" @ONLY)

if(NOT EXISTS ${FALCON_MBEDTLS_DIR}/library/ssl_tls.c)
    message(FATAL_ERROR "no mbedTLS 3.6 source in ${FALCON_MBEDTLS_DIR}: set FALCON_MBEDTLS_DIR")
endif()
file(GLOB FALCON_MBEDTLS_SOURCES ${FALCON_MBEDTLS_DIR}/library/*.c)
add_library(falcon_3ds_mbedtls STATIC ${FALCON_MBEDTLS_SOURCES})
target_include_directories(falcon_3ds_mbedtls PUBLIC ${FALCON_MBEDTLS_DIR}/include PRIVATE ${FALCON_MBEDTLS_DIR}/library)
target_compile_definitions(falcon_3ds_mbedtls PUBLIC MBEDTLS_USER_CONFIG_FILE="${FALCON_IO_DIR}/mbedtls_3ds_config.h")
get_filename_component(FALCON_MBEDTLS_REAL "${FALCON_MBEDTLS_DIR}" REALPATH)  # (its messages name its files: not with the builder's own folders)
target_compile_options(falcon_3ds_mbedtls PRIVATE -O2 -ffunction-sections -fdata-sections "-ffile-prefix-map=${FALCON_MBEDTLS_DIR}=mbedtls" "-ffile-prefix-map=${FALCON_MBEDTLS_REAL}=mbedtls")

function(falcon_3ds_add_io target)
    target_sources(${target} PRIVATE ${FALCON_IO_DIR}/net_3ds.cpp ${FALCON_IO_DIR}/crypto_3ds.cpp)
    target_include_directories(${target} BEFORE PRIVATE ${FALCON_IO_DIR}/shim)
    target_include_directories(${target} PRIVATE ${CMAKE_BINARY_DIR}/io_generated)
    target_link_libraries(${target} PRIVATE falcon_3ds_mbedtls)
    # net_3ds.cpp waits for the sockets itself: see its head.
    foreach(call socket connect recv send poll fcntl setsockopt)
        target_link_options(${target} PRIVATE -Wl,--wrap=${call})
    endforeach()
endfunction()

if(TARGET falcon_3ds_game)
    falcon_3ds_add_io(falcon_3ds_game)
endif()
