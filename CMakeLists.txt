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

if(MSVC)
    target_compile_options(proton-port-sync PRIVATE /W4 /permissive- /utf-8)
    set_property(TARGET proton-port-sync PROPERTY
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
