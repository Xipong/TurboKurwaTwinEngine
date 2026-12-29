# SDL owns the same event, audio and presentation sources in the player
# and in the synthetic controller fixture. Only the player needs game code.
include_guard(DIRECTORY)
function(ps2_add_desktop)
    if(WIN32)
        set(SDL2_NO_MWINDOWS ON)
        list(APPEND CMAKE_PREFIX_PATH "${CMAKE_SOURCE_DIR}/third_party/sdl2")
    endif()
    if(PS2_GENERATED)
        find_package(SDL2 REQUIRED)
    elseif(NOT TARGET SDL2::SDL2)
        find_package(SDL2 QUIET)
        if(NOT TARGET SDL2::SDL2)
            return()
        endif()
    endif()

    set(window_sources
        host/window.cpp host/keymap.cpp host/quickmenu.cpp
        host/window/bindings.cpp host/window/input.cpp
        host/window/presentation.cpp host/window/settings.cpp
        "${PS2_RUNTIME_ROOT}/host/stretch.cpp"
        "${PS2_RUNTIME_ROOT}/host/window/audio.cpp"
        "${PS2_RUNTIME_ROOT}/host/window/diagnostics.cpp"
        "${PS2_RUNTIME_ROOT}/host/window/pacing.cpp"
        ${ARGN})
    add_executable(ps2padtest EXCLUDE_FROM_ALL host/pad_test.cpp ${window_sources})
    target_include_directories(ps2padtest PRIVATE runtime/src host)
    target_link_libraries(ps2padtest PRIVATE ps2runtime SDL2::SDL2)
    if(WIN32)
        target_link_libraries(ps2padtest PRIVATE psapi)
    endif()
    if(NOT PS2_GENERATED)
        return()
    endif()

    add_executable(ps2run host/main.cpp "${PS2_RUNTIME_ROOT}/host/crash.cpp" ${window_sources})
    target_link_libraries(ps2run PRIVATE ps2game ps2runtime SDL2::SDL2)
    target_include_directories(ps2run PRIVATE host)
    at1_apply_player_optimization(ps2run)
    if(WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_link_options(ps2run PRIVATE -Wl,--build-id)
    endif()
    if(WIN32)
        # Keep the test as a console program and give the player its GUI entry.
        target_link_libraries(ps2run PRIVATE psapi)
        target_link_options(ps2run PRIVATE -Wl,--stack,16777216)
        set_target_properties(ps2run PROPERTIES WIN32_EXECUTABLE ON)
        add_custom_command(TARGET ps2run POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:SDL2::SDL2> $<TARGET_FILE_DIR:ps2run>)
    else()
        target_link_libraries(ps2run PRIVATE ${CMAKE_DL_LIBS})
    endif()
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
        if(WIN32)
            target_sources(ps2run PRIVATE "${PS2_RUNTIME_ROOT}/host/profile_win.cpp")
            target_compile_definitions(ps2run PRIVATE PS2_PROFILE)
            target_link_libraries(ps2run PRIVATE winmm)
        elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            target_sources(ps2run PRIVATE "${PS2_RUNTIME_ROOT}/host/profile.cpp")
            target_compile_definitions(ps2run PRIVATE PS2_PROFILE)
        endif()
    endif()
endfunction()
