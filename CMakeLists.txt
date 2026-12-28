cmake_minimum_required(VERSION 3.16)

project(proton-port-sync VERSION 1.0.0 LANGUAGES CXX)

if(POLICY CMP0091)
    cmake_policy(SET CMP0091 NEW)  # static MSVC runtime via MSVC_RUNTIME_LIBRARY
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(proton-port-sync
    src/main.cpp
    src/natpmp.cpp
    src/qbittorrent.cpp
)

target_compile_definitions(proton-port-sync PRIVATE
    PROJECT_VERSION="${PROJECT_VERSION}"
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)

target_link_libraries(proton-port-sync PRIVATE ws2_32 winhttp)

# Keep a local config.ini (gitignored) alongside the built exe, since the exe
# looks for config.ini in its own directory by default.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/config.ini")
    add_custom_command(TARGET proton-port-sync POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/config.ini"
            "$<TARGET_FILE_DIR:proton-port-sync>/config.ini"
        COMMENT "Copying config.ini next to the executable")
endif()

# Hidden-window launcher for the scheduled task.
add_custom_command(TARGET proton-port-sync POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/run_hidden.vbs"
        "$<TARGET_FILE_DIR:proton-port-sync>/run_hidden.vbs"
    COMMENT "Copying run_hidden.vbs next to the executable")

if(MSVC)
    target_compile_options(proton-port-sync PRIVATE /W4 /permissive- /utf-8)
    set_property(TARGET proton-port-sync PROPERTY
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
