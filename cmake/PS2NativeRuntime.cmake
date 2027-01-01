# Include from a consumer directory to compile the runtime against its ABI.
include_guard(DIRECTORY)
get_filename_component(PS2_RUNTIME_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
include("${CMAKE_CURRENT_LIST_DIR}/optimization.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/desktop.cmake")
include("${PS2_RUNTIME_ROOT}/engine/native_scene.cmake")

add_library(ps2_headers INTERFACE)
add_library(PS2::Headers ALIAS ps2_headers)
target_compile_features(ps2_headers INTERFACE cxx_std_20)
target_include_directories(ps2_headers INTERFACE
    "${PS2_RUNTIME_ROOT}/runtime/include" "${PS2_RUNTIME_ROOT}/engine/include")
set(PS2_RUNTIME_INTERNALS
    "${PS2_RUNTIME_ROOT}/runtime/src" "${PS2_RUNTIME_ROOT}/runtime/src/iop"
    "${PS2_RUNTIME_ROOT}/runtime/src/ipu" "${PS2_RUNTIME_ROOT}/runtime/src/render"
    "${PS2_RUNTIME_ROOT}/runtime/src/render/gpu" "${PS2_RUNTIME_ROOT}/host")

function(ps2_add_translator target)
    add_executable(${target}
        "${PS2_RUNTIME_ROOT}/recomp/codegen.cpp"
        "${PS2_RUNTIME_ROOT}/recomp/main.cpp"
        "${PS2_RUNTIME_ROOT}/recomp/r5900.cpp"
        "${PS2_RUNTIME_ROOT}/recomp/elf.cpp"
        "${PS2_RUNTIME_ROOT}/recomp/analysis.cpp")
    target_link_libraries(${target} PRIVATE PS2::Headers)
    target_compile_options(${target} PRIVATE -Wall -Wextra)
endfunction()

# Dispatch and the EE use inline RAM operations and machine hooks supplied by
# each adapter. Compile with the adapter target's headers, PCH and definitions.
function(ps2_attach_runtime target)
    target_link_libraries(${target} PUBLIC PS2::Headers)
    target_include_directories(${target} PRIVATE ${PS2_RUNTIME_INTERNALS})
    set(src "${PS2_RUNTIME_ROOT}/runtime/src")
    target_sources(${target} PRIVATE "${src}/os.cpp" "${src}/cop.cpp"
        "${src}/dispatch.cpp" "${src}/ee_interrupts.cpp"
        "${src}/ipu/idct.cpp" "${src}/ipu/ipu.cpp"
        "${src}/ee/memory.cpp" "${src}/dmac.cpp" "${src}/ee/vu0_micro.cpp"
        "${src}/ee/kernel.cpp" "${src}/ee/hw.cpp"
        "${src}/iop/cpu.cpp" "${src}/iop/kernel.cpp" "${src}/iop/hw.cpp"
        "${src}/iop/io.cpp" "${src}/iop/libs.cpp" "${src}/iop/sif.cpp"
        "${src}/iop/cdvd.cpp" "${src}/iop/cdvdfsv.cpp"
        "${src}/iop/sio2.cpp" "${src}/iop/card_filesystem.cpp" "${src}/iop/spu2.cpp")
    set_source_files_properties("${src}/ipu/idct.cpp" PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
endfunction()

# Optional native sources; adapters choose them only when their media contracts
# match. No IOP/SPU2/SDL ownership or vendor decoder is forced on other games.
function(ps2_attach_audio_sources target)
    target_link_libraries(${target} PRIVATE PS2::Headers)
    target_include_directories(${target} PRIVATE "${PS2_RUNTIME_ROOT}/runtime/src/iop")
    target_sources(${target} PRIVATE
        "${PS2_RUNTIME_ROOT}/runtime/src/iop/native_adx.cpp"
        "${PS2_RUNTIME_ROOT}/runtime/src/iop/native_lossless_music.cpp")
endfunction()

# Bounded packet transports are only needed by adapters sending byte payloads.
function(ps2_attach_packet_ring target)
    target_sources(${target} PRIVATE "${PS2_RUNTIME_ROOT}/runtime/src/render/packet_ring.cpp")
    target_include_directories(${target} PRIVATE "${PS2_RUNTIME_ROOT}/runtime/src")
    if(WIN32)
        target_link_libraries(${target} PRIVATE synchronization)
    endif()
endfunction()
