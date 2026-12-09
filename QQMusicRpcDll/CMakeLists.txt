cmake_minimum_required(VERSION 3.20)
cmake_policy(SET CMP0091 NEW)
project(QQMusicRpcDll LANGUAGES CXX)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "QQMusicRpcDll must be built as 32-bit (x86 / Win32) to match QQMusic.exe.")
endif()

add_library(msimg32 SHARED
    src/dllmain.cpp
    src/discord_ipc.cpp
    src/qqmusic_rpc.cpp
    src/msimg32.def
)

target_compile_features(msimg32 PRIVATE cxx_std_17)
target_compile_definitions(msimg32 PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)

if(MSVC)
    target_compile_options(msimg32 PRIVATE /W4 /O2)
    set_target_properties(msimg32 PROPERTIES
        MSVC_RUNTIME_LIBRARY "MultiThreaded"
        OUTPUT_NAME "msimg32"
        PREFIX ""
    )
else()
    target_compile_options(msimg32 PRIVATE -Wall -Wextra -O2)
    target_link_options(msimg32 PRIVATE -static -static-libgcc -static-libstdc++)
    set_target_properties(msimg32 PROPERTIES
        OUTPUT_NAME "msimg32"
        PREFIX ""
    )
endif()
