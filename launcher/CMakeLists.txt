# Firecrest Builder (README.md): makes Firecrest for a console from the player's own copy of the game.
#
#   cmake --build --preset launcher        builds dist-launcher/FirecrestBuilder.exe
#
# Not part of the ordinary build: it carries the Wii's programs, which are built first (ports/wii/README.md), into FALCON_WII_BUILD_DIR.
# On other systems there is no window, only what the tests and CI use: the logic, and falcon_fetch_game.
set(FALCON_WII_BUILD_DIR "${CMAKE_SOURCE_DIR}/build-wii" CACHE PATH "Where falcon_wii_game.dol and falcon_wii_forwarder.dol are")
set(FALCON_DATA_TABLES_FROM "" CACHE PATH "The folder with Falcon's data tables (empty: the newest complete export on this PC)")
set(FALCON_LAUNCHER_DIST "${CMAKE_SOURCE_DIR}/dist-launcher" CACHE PATH "Where the finished builder is placed")

# ---------------------------------------------------------------------------
# The logic (no window). Tested on its own.
# ---------------------------------------------------------------------------
add_library(falcon_launcher_core STATIC EXCLUDE_FROM_ALL
    src/util.cpp
    src/url.cpp
    src/sha1.cpp
    src/game_files.cpp
    src/legacy4j.cpp
    src/package.cpp
    src/packs.cpp
    "${CMAKE_SOURCE_DIR}/tools/animation_reader.cpp"
)
target_include_directories(falcon_launcher_core PUBLIC src "${CMAKE_SOURCE_DIR}/tools" "${CMAKE_SOURCE_DIR}/ports/wii/tools")
target_compile_definitions(falcon_launcher_core PUBLIC
    FALCON_LAUNCHER_VERSION="${PROJECT_VERSION}")
target_link_libraries(falcon_launcher_core PUBLIC falcon::core nlohmann_json::nlohmann_json PRIVATE falcon_warnings)
if(WIN32)
    target_sources(falcon_launcher_core PRIVATE
        src/http.cpp  # WinHTTP
        src/resources.cpp
        src/wad.cpp
        src/wii.cpp
        src/app.cpp
        "${CMAKE_SOURCE_DIR}/ports/wii/tools/icon_baker.cpp")
    target_compile_definitions(falcon_launcher_core PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
    target_link_libraries(falcon_launcher_core PUBLIC winhttp bcrypt crypt32 ole32 shell32 shlwapi uuid advapi32)
else()
    target_sources(falcon_launcher_core PRIVATE src/http_posix.cpp)  # (HTTP/1.1 over OpenSSL, with the game's src/platform/tls_http.cpp)
endif()

# The game's files as a player's computer would get them, for the tests that need them: falcon_fetch_game <folder> <tables.zip>
add_executable(falcon_fetch_game EXCLUDE_FROM_ALL src/fetch_game.cpp)
target_link_libraries(falcon_fetch_game PRIVATE falcon_launcher_core falcon_warnings)

if(FALCON_BUILD_TESTS)
    add_executable(falcon_launcher_tests EXCLUDE_FROM_ALL tests/launcher_tests.cpp)
    target_link_libraries(falcon_launcher_tests PRIVATE falcon_launcher_core falcon_stb falcon_warnings)
    add_test(NAME falcon_launcher_tests COMMAND falcon_launcher_tests)
    if(TARGET check)
        add_dependencies(check falcon_launcher_tests)
    endif()
endif()

if(NOT WIN32)
    return()
endif()

# ---------------------------------------------------------------------------
# WebView2 SDK: the headers and the 190 KB loader DLL (which finds the runtime Windows already has).
# ---------------------------------------------------------------------------
set(FALCON_WEBVIEW2_VERSION 1.0.4314.35)
FetchContent_Declare(webview2
    URL           https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/${FALCON_WEBVIEW2_VERSION}/microsoft.web.webview2.${FALCON_WEBVIEW2_VERSION}.nupkg
    URL_HASH      SHA256=90778DEB1B77E36292828B4B5833C9255C27533F40E0DDD55891AE718944EDC4
    DOWNLOAD_NAME microsoft.web.webview2.${FALCON_WEBVIEW2_VERSION}.zip
)
FetchContent_MakeAvailable(webview2)
set(WV2_LOADER "${webview2_SOURCE_DIR}/build/native/x64/WebView2Loader.dll")

# ---------------------------------------------------------------------------
# What the program carries: the page, the Wii's game, the contents of its channel, and the data tables.
# ---------------------------------------------------------------------------
find_package(Python3 COMPONENTS Interpreter)
set(UI_PAGE     "${CMAKE_CURRENT_SOURCE_DIR}/ui/index.html")
set(WII_GAME    "${FALCON_WII_BUILD_DIR}/falcon_wii_game.dol")
set(WII_FORWARD "${FALCON_WII_BUILD_DIR}/falcon_wii_forwarder.dol")
set(WII_CHANNEL "${CMAKE_CURRENT_BINARY_DIR}/wii_channel.bin")
set(DATA_TABLES "${CMAKE_CURRENT_BINARY_DIR}/data_tables.zip")
set(PC_GAME     "${CMAKE_BINARY_DIR}/Falcon.exe")  # (falcon_client)
add_custom_command(OUTPUT "${WII_CHANNEL}"
    COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_SOURCE_DIR}/ports/wii/make_wad.py" --dol "${WII_FORWARD}" --contents "${WII_CHANNEL}"
    DEPENDS "${WII_FORWARD}" "${CMAKE_SOURCE_DIR}/ports/wii/make_wad.py"
    COMMENT "Packing the Wii channel's contents"
    VERBATIM)
add_custom_command(OUTPUT "${DATA_TABLES}"
    COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File "${CMAKE_SOURCE_DIR}/tools/make_data_tables.ps1" -Out "${DATA_TABLES}" "$<$<BOOL:${FALCON_DATA_TABLES_FROM}>:-From;${FALCON_DATA_TABLES_FROM}>"
    DEPENDS "${CMAKE_SOURCE_DIR}/tools/make_data_tables.ps1"
    COMMENT "Packing Falcon's data tables"
    COMMAND_EXPAND_LISTS
    VERBATIM)

set(LAUNCHER_RC "${CMAKE_CURRENT_BINARY_DIR}/falcon_builder.rc")
file(GENERATE OUTPUT "${LAUNCHER_RC}" CONTENT
"1 ICON \"${FALCON_ICO}\"
1 24 \"${CMAKE_CURRENT_SOURCE_DIR}/src/launcher.manifest\"
BUILDER_UI RCDATA \"${UI_PAGE}\"
WII_GAME RCDATA \"${WII_GAME}\"
WII_CHANNEL RCDATA \"${WII_CHANNEL}\"
DATA_TABLES RCDATA \"${DATA_TABLES}\"
PC_GAME RCDATA \"${PC_GAME}\"
WEBVIEW2_LOADER RCDATA \"${WV2_LOADER}\"

1 VERSIONINFO
FILEVERSION ${PROJECT_VERSION_MAJOR},${PROJECT_VERSION_MINOR},${PROJECT_VERSION_PATCH},0
PRODUCTVERSION ${PROJECT_VERSION_MAJOR},${PROJECT_VERSION_MINOR},${PROJECT_VERSION_PATCH},0
{
    BLOCK \"StringFileInfo\"
    {
        BLOCK \"040904B0\"
        {
            VALUE \"FileDescription\", \"Firecrest Builder\"
            VALUE \"ProductName\", \"Firecrest Builder\"
            VALUE \"InternalName\", \"FirecrestBuilder\"
            VALUE \"OriginalFilename\", \"FirecrestBuilder.exe\"
            VALUE \"FileVersion\", \"${PROJECT_VERSION}\"
            VALUE \"ProductVersion\", \"${PROJECT_VERSION}\"
        }
    }
    BLOCK \"VarFileInfo\"
    {
        VALUE \"Translation\", 0x409, 1200
    }
}
")
set_source_files_properties("${LAUNCHER_RC}" PROPERTIES GENERATED TRUE
    OBJECT_DEPENDS "${UI_PAGE};${WII_GAME};${WII_CHANNEL};${DATA_TABLES};${PC_GAME};${WV2_LOADER};${FALCON_ICO}")
# (Its own target so windres gets no -I flags, as with the game's resource file.)
add_custom_target(falcon_launcher_parts DEPENDS "${WII_CHANNEL}" "${DATA_TABLES}")
add_library(falcon_launcher_rc OBJECT EXCLUDE_FROM_ALL "${LAUNCHER_RC}")
add_dependencies(falcon_launcher_rc falcon_launcher_parts falcon_client)

add_executable(falcon_launcher WIN32 EXCLUDE_FROM_ALL
    src/main.cpp
    src/webview_host.cpp
    $<TARGET_OBJECTS:falcon_launcher_rc>)
target_include_directories(falcon_launcher SYSTEM PRIVATE "${webview2_SOURCE_DIR}/build/native/include")
target_link_libraries(falcon_launcher PRIVATE falcon_launcher_core falcon_warnings gdi32 user32 comctl32 dwmapi)
set_target_properties(falcon_launcher PROPERTIES OUTPUT_NAME "FirecrestBuilder")
if(MINGW)
    target_link_options(falcon_launcher PRIVATE -static)
endif()
if(MSVC)
    target_link_options(falcon_launcher PRIVATE /MANIFEST:NO)  # (the manifest is the .rc's launcher.manifest; MSVC's own would be a second one)
else()
    target_link_options(falcon_launcher PRIVATE $<$<CONFIG:Release>:-s>)
endif()

add_custom_command(TARGET falcon_launcher POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${FALCON_LAUNCHER_DIST}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:falcon_launcher>" "${FALCON_LAUNCHER_DIST}/FirecrestBuilder.exe"
    COMMENT "Placing FirecrestBuilder.exe in dist-launcher/"
    VERBATIM)
