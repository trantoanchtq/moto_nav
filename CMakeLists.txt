cmake_minimum_required(VERSION 3.20)
project(moto_nav LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(MOTONAV_NO_SDL2 "Build sim_pc without SDL2 (Win32 GDI fallback)" OFF)

add_library(motonav_core STATIC
    protocol/protocol_v2.cpp
    core/map_state.cpp
    core/dead_reckoning.cpp
    core/band_renderer.cpp
    core/hud_240x320.cpp
    core/moto_nav_engine.cpp
)

target_include_directories(motonav_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/protocol
    ${CMAKE_CURRENT_SOURCE_DIR}/core
)

if(MSVC)
    target_compile_options(motonav_core PRIVATE /W4 /utf-8)
else()
    target_compile_options(motonav_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(test_moto_nav
    tests/test_moto_nav.cpp
)
target_link_libraries(test_moto_nav PRIVATE motonav_core)
if(MINGW)
    target_link_options(test_moto_nav PRIVATE -static-libgcc -static-libstdc++)
endif()

add_executable(sim_pc
    sim_pc/main_sim.cpp
)
target_link_libraries(sim_pc PRIVATE motonav_core)
target_include_directories(sim_pc PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)

if(WIN32)
    target_link_libraries(sim_pc PRIVATE ws2_32 gdi32 user32)
endif()

if(NOT MOTONAV_NO_SDL2)
    find_path(SDL2_INCLUDE_DIR SDL2/SDL.h
        HINTS "C:/msys64/ucrt64/include" "C:/msys64/mingw64/include"
    )
    find_library(SDL2_LIB NAMES SDL2
        HINTS "C:/msys64/ucrt64/lib" "C:/msys64/mingw64/lib"
    )
    if(SDL2_INCLUDE_DIR AND SDL2_LIB)
        message(STATUS "SDL2 found: ${SDL2_INCLUDE_DIR} / ${SDL2_LIB}")
        target_compile_definitions(sim_pc PRIVATE MOTONAV_USE_SDL2=1 SDL_MAIN_HANDLED=1)
        target_include_directories(sim_pc PRIVATE ${SDL2_INCLUDE_DIR})
        target_link_libraries(sim_pc PRIVATE ${SDL2_LIB})
        find_file(SDL2_DLL_PATH SDL2.dll
            HINTS "C:/msys64/ucrt64/bin" "C:/msys64/mingw64/bin"
        )
        if(SDL2_DLL_PATH)
            add_custom_command(TARGET sim_pc POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "${SDL2_DLL_PATH}" "$<TARGET_FILE_DIR:sim_pc>/SDL2.dll"
            )
        endif()
    else()
        message(STATUS "SDL2 not found; sim_pc will use Win32 GDI DIBSection fallback")
    endif()
endif()

if(MINGW)
    target_link_options(sim_pc PRIVATE -static-libgcc -static-libstdc++)
    find_file(WINPTHREAD_DLL_PATH libwinpthread-1.dll
        HINTS "C:/msys64/ucrt64/bin" "C:/msys64/mingw64/bin"
    )
    if(WINPTHREAD_DLL_PATH)
        add_custom_command(TARGET sim_pc POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${WINPTHREAD_DLL_PATH}" "$<TARGET_FILE_DIR:sim_pc>/libwinpthread-1.dll"
        )
    endif()
endif()
