# Both native adapters build these tests against their own ps2runtime.
# Adapter fixtures supply device bindings and media layout. Tests that need
# no adapter-specific entry point compile directly from the pinned Core.
function(ps2_runtime_test target)
    add_executable(${target} EXCLUDE_FROM_ALL ${ARGN})
    target_include_directories(${target} PRIVATE runtime/src "${PS2_RUNTIME_ROOT}/tests")
    target_link_libraries(${target} PRIVATE ps2runtime)
endfunction()

function(ps2_add_runtime_tests)
    set(fixtures "${PS2_RUNTIME_ROOT}/tests")
    ps2_runtime_test(ps2admaprogresstest "${fixtures}/adma_progress.cpp")
    add_executable(ps2replaytest EXCLUDE_FROM_ALL "${fixtures}/async_replay_record.cpp")
    target_include_directories(ps2replaytest PRIVATE runtime/src runtime/include)
    target_compile_options(ps2replaytest PRIVATE -UNDEBUG)
    if(WIN32)
        target_link_libraries(ps2replaytest PRIVATE synchronization)
        add_executable(ps2windowscrashreporttest EXCLUDE_FROM_ALL "${fixtures}/windows_crash_report.cpp" "${PS2_RUNTIME_ROOT}/host/crash.cpp")
        target_include_directories(ps2windowscrashreporttest PRIVATE host runtime/include)
    else()
        target_link_libraries(ps2replaytest PRIVATE pthread)
    endif()
    ps2_runtime_test(ps2icachetest "${fixtures}/ee_icache.cpp")
    ps2_runtime_test(ps2eipendingtest "${fixtures}/ei_pending.cpp")
    ps2_runtime_test(ps2vuregtest tests/test_vu_regression.cpp)
    ps2_runtime_test(ps2viftest tests/vif_cycle.cpp)
    ps2_runtime_test(ps2vifunpacktest "${fixtures}/vif_unpack_modes.cpp")

    ps2_runtime_test(ps2thbasetest "${fixtures}/iop_thbase.cpp")
    ps2_runtime_test(ps2iopmediatest tests/iop_media.cpp)
    ps2_runtime_test(ps2iopservicestest "${fixtures}/iop_services.cpp")
    ps2_runtime_test(ps2iopboundstest tests/iop_bounds.cpp)
    ps2_runtime_test(ps2iopdecodetest "${fixtures}/iop_decode.cpp")
    ps2_runtime_test(ps2iopresettest tests/iop_reboot.cpp)
    ps2_runtime_test(ps2iopbootflagstest tests/iop_boot_flags.cpp)
    ps2_runtime_test(ps2iomandrvtest "${fixtures}/ioman_drivers.cpp")
    ps2_runtime_test(ps2sifsprtest "${fixtures}/sif_spr_dma.cpp")
    ps2_runtime_test(ps2sifunhandledtest "${fixtures}/sif_unhandled_cmd.cpp")
    ps2_runtime_test(ps2loadfileelftest tests/loadfile_elf.cpp)
    ps2_runtime_test(ps2sifcmdtest "${fixtures}/sif_cmd_intr.cpp")
    ps2_runtime_test(ps2sifdmatest "${fixtures}/sif_dma_intr.cpp")
    ps2_runtime_test(ps2sifrpcstatetest "${fixtures}/sif_rpc_state.cpp")
    ps2_runtime_test(ps2sifcalllogtest "${fixtures}/sif_call_log.cpp")
    ps2_runtime_test(ps2discinputtest tests/disc_input.cpp)
    ps2_runtime_test(ps2cdvdsctest "${fixtures}/cdvd_sc_rc.cpp")
    ps2_runtime_test(ps2fileiolayoutstest tests/fileio_layouts.cpp)
    ps2_runtime_test(ps2cdvdstreamstattest tests/cdvd_stream_stat.cpp)

    # Run the same synthetic devices through each linked consumer. Card
    # publication uses the caller's own scratch directory and oracle.
    set(checks
        ps2admaprogresstest ps2replaytest ps2eipendingtest
        ps2vuregtest ps2viftest ps2vifunpacktest
        ps2thbasetest ps2iopmediatest ps2iopservicestest ps2iopboundstest ps2iopdecodetest
        ps2iopresettest ps2iopbootflagstest ps2iomandrvtest
        ps2sifsprtest ps2sifunhandledtest ps2loadfileelftest ps2sifcmdtest
        ps2sifdmatest ps2sifrpcstatetest ps2sifcalllogtest ps2discinputtest
        ps2cdvdsctest ps2fileiolayoutstest ps2cdvdstreamstattest)
    set(commands)
    foreach(check IN LISTS checks)
        list(APPEND commands COMMAND "$<TARGET_FILE:${check}>")
    endforeach()
    foreach(number IN ITEMS 0x64 0x68 -0x68)
        foreach(mode RANGE 0 3)
            list(APPEND commands COMMAND "$<TARGET_FILE:ps2icachetest>" "${mode}" "${number}")
        endforeach()
    endforeach()
    add_custom_target(ps2runtimechecks ${commands} DEPENDS ${checks} ps2icachetest
                      WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" VERBATIM USES_TERMINAL)

    # Link the instrumented OS implementation before the production archive.
    ps2_runtime_test(ps2savetest tests/save_files.cpp "${PS2_RUNTIME_ROOT}/runtime/src/os.cpp")
    target_compile_definitions(ps2savetest PRIVATE PS2_SAVE_FILES_TEST=1)

    add_executable(ps2bigstacktest EXCLUDE_FROM_ALL "${fixtures}/big_stack.cpp")
    target_link_libraries(ps2bigstacktest PRIVATE pthread)
    add_executable(ps2vu0inlinetest EXCLUDE_FROM_ALL "${fixtures}/vu0_inline.cpp" "${PS2_RUNTIME_ROOT}/recomp/r5900.cpp")
    target_include_directories(ps2vu0inlinetest PRIVATE runtime/include "${PS2_RUNTIME_ROOT}/recomp")
endfunction()
