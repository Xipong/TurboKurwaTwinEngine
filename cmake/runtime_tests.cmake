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
    ps2_runtime_test(ps2icachetest "${fixtures}/ee_icache.cpp")
    ps2_runtime_test(ps2eipendingtest tests/ei_pending.cpp)
    ps2_runtime_test(ps2vuregtest tests/test_vu_regression.cpp)
    ps2_runtime_test(ps2viftest tests/vif_cycle.cpp)
    ps2_runtime_test(ps2vifunpacktest "${fixtures}/vif_unpack_modes.cpp")

    ps2_runtime_test(ps2thbasetest tests/iop_thbase.cpp)
    ps2_runtime_test(ps2iopboundstest tests/iop_bounds.cpp)
    ps2_runtime_test(ps2iopdecodetest "${fixtures}/iop_decode.cpp")
    ps2_runtime_test(ps2iopresettest tests/iop_reboot.cpp)
    ps2_runtime_test(ps2iopbootflagstest tests/iop_boot_flags.cpp)
    ps2_runtime_test(ps2iomandrvtest "${fixtures}/ioman_drivers.cpp")
    ps2_runtime_test(ps2sifsprtest tests/sif_spr_dma.cpp)
    ps2_runtime_test(ps2sifunhandledtest tests/sif_unhandled_cmd.cpp)
    ps2_runtime_test(ps2sifdmatest "${fixtures}/sif_dma_intr.cpp")
    ps2_runtime_test(ps2sifcalllogtest "${fixtures}/sif_call_log.cpp")
    ps2_runtime_test(ps2discinputtest tests/disc_input.cpp)
    ps2_runtime_test(ps2cdvdsctest tests/cdvd_sc_rc.cpp)
    ps2_runtime_test(ps2fileiolayoutstest tests/fileio_layouts.cpp)
    ps2_runtime_test(ps2cdvdstreamstattest tests/cdvd_stream_stat.cpp)

    # Link the instrumented OS implementation before the production archive.
    ps2_runtime_test(ps2savetest tests/save_files.cpp "${PS2_RUNTIME_ROOT}/runtime/src/os.cpp")
    target_compile_definitions(ps2savetest PRIVATE PS2_SAVE_FILES_TEST=1)

    add_executable(ps2bigstacktest EXCLUDE_FROM_ALL "${fixtures}/big_stack.cpp")
    target_link_libraries(ps2bigstacktest PRIVATE pthread)
    add_executable(ps2vu0inlinetest EXCLUDE_FROM_ALL "${fixtures}/vu0_inline.cpp" "${PS2_RUNTIME_ROOT}/recomp/r5900.cpp")
    target_include_directories(ps2vu0inlinetest PRIVATE runtime/include "${PS2_RUNTIME_ROOT}/recomp")
endfunction()
