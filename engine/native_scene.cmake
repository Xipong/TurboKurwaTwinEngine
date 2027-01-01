# The renderer core has no game-owned source file. Consumers select the
# MaterialProfile and supply their own scene author, resource and input hooks.
function(ps2_add_native_scene target kind)
    add_library(${target} ${kind}
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/material_pipeline.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/texture_resource_manager.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/vulkan_scene.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/visual_scene.cpp")
    target_compile_features(${target} PUBLIC cxx_std_20)
    target_include_directories(${target} PUBLIC "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/include")
    target_link_libraries(${target} PUBLIC at1_vulkan)
    if(COMMAND at1_apply_player_optimization)
        at1_apply_player_optimization(${target})
    endif()
endfunction()

# Attach separately: games that do not submit sprite groups need neither the
# HSE geometry code nor the Vulkan recording and attachment caches.
function(ps2_attach_sprite_geometry target)
    target_sources(${target} PRIVATE
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/effect_wave.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/hse_geometry.cpp")
    target_link_libraries(${target} PRIVATE PS2::Headers)
endfunction()

function(ps2_attach_effect_renderer target)
    target_sources(${target} PRIVATE
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/scene_renderer.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/vulkan_effect.cpp")
    target_link_libraries(${target} PRIVATE PS2::Headers)
endfunction()
