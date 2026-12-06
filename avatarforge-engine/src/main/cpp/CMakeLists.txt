cmake_minimum_required(VERSION 3.22)
project(mega_hub_avatarforge LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Keep AvatarForge's numerical safeguards: do not use fast-math for geometry.
set(AF_OPT_FLAGS "-O3" CACHE STRING "AvatarForge core optimization flags")
set(AF_KERNEL_FLAGS ${AF_OPT_FLAGS} -fno-math-errno -fno-finite-math-only -ffp-contract=off)

add_library(afcore SHARED
    src/af_anatomy.cpp
    src/af_anim_player.cpp
    src/af_autorig.cpp
    src/af_body.cpp
    src/render/af_avatar_lod.cpp
    src/af_engine.cpp
    src/af_face.cpp
    src/af_field.cpp
    src/af_glb.cpp
    src/af_glb_read.cpp
    src/af_hair_cards.cpp
    src/af_json.cpp
    src/af_image.cpp
    src/af_isosurface.cpp
    src/af_kit_loader.cpp
    src/af_png.cpp
    src/af_png_decode.cpp
    src/af_prompt.cpp
    src/af_retarget.cpp
    src/af_rig.cpp
    src/af_scene.cpp
    src/af_scene_bridge.cpp
    src/af_profiler.cpp
    src/af_spec.cpp
    src/af_texture.cpp
    src/af_uv.cpp)
target_include_directories(afcore
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(afcore PRIVATE ${AF_KERNEL_FLAGS} -Wall -Wextra)
target_link_libraries(afcore PRIVATE z ${CMAKE_DL_LIBS})
if(ANDROID)
    # AImageDecoder is API 30+; symbols are resolved dynamically to preserve minSdk 26.
    target_link_libraries(afcore PRIVATE dl log)
endif()

# AvatarForge custom PBR renderer, copied from the canonical engine source.
# The Hub defaults to OpenGL ES 3.1/3.2 across hardware devices and emulators so the verified
# MetaHuman GLES shader pipeline (dual-mesh cornea, hair cards, GPU FaceRig, ACES, CAS) runs
# everywhere. The Vulkan backend source (af_vk.cpp) stays buildable via -DAF_ENABLE_VULKAN=ON.
option(AF_ENABLE_VULKAN "Build the Vulkan backend into libafrender (opt-in; Hub defaults to OpenGL ES)" OFF)
if(ANDROID)
    set(AF_RENDER_SOURCES
        src/render/af_render.cpp
        src/render/af_render_capi.cpp
        src/render/af_gl.cpp
        src/render/af_shaders.cpp)
    set(AF_RENDER_SYSTEM_LIBS EGL GLESv3 android log)
    if(AF_ENABLE_VULKAN)
        list(APPEND AF_RENDER_SOURCES src/render/af_vk.cpp)
        list(APPEND AF_RENDER_SYSTEM_LIBS vulkan)
    endif()
    add_library(afrender SHARED ${AF_RENDER_SOURCES})
    target_include_directories(afrender
        PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/src/render)
    target_compile_options(afrender PRIVATE ${AF_OPT_FLAGS} -Wall -Wextra)
    if(AF_ENABLE_VULKAN)
        target_compile_definitions(afrender PRIVATE AF_ENABLE_VULKAN=1)
    endif()
    target_link_libraries(afrender PUBLIC afcore PRIVATE ${AF_RENDER_SYSTEM_LIBS})
endif()
set_target_properties(afcore PROPERTIES VERSION "" SOVERSION "" PREFIX "lib")

if(ANDROID)
    add_library(mega_hub_avatarforge SHARED
        avatarforge_jni.cpp
        avatarforge_renderer_jni.cpp)
    target_include_directories(mega_hub_avatarforge PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/src/render)
    target_compile_options(mega_hub_avatarforge PRIVATE -O2 -Wall -Wextra)
    target_link_libraries(mega_hub_avatarforge PRIVATE afcore afrender android log)
endif()

# Host-side native regression test. Kept out of Android NDK builds.
if(BUILD_TESTING AND NOT ANDROID)
    find_package(Threads REQUIRED)
    enable_testing()
    add_executable(af_portrait_camera_test
        ${CMAKE_CURRENT_SOURCE_DIR}/../../test/cpp/portrait_camera_test.cpp)
    target_include_directories(af_portrait_camera_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/render ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME portrait_camera_regression COMMAND af_portrait_camera_test)
    add_executable(af_native_sampling_test
        ${CMAKE_CURRENT_SOURCE_DIR}/../../test/cpp/native_sampling_test.cpp)
    target_include_directories(af_native_sampling_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(af_native_sampling_test PRIVATE afcore Threads::Threads)
    add_test(NAME native_sampling_regression COMMAND af_native_sampling_test)

    add_executable(af_anthropometry_test
        ${CMAKE_CURRENT_SOURCE_DIR}/../../test/cpp/anthropometry_audit_test.cpp)
    target_include_directories(af_anthropometry_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(af_anthropometry_test PRIVATE afcore Threads::Threads)
    add_test(NAME anthropometry_audit_regression COMMAND af_anthropometry_test)

    add_executable(af_glb_extension_test
        ${CMAKE_CURRENT_SOURCE_DIR}/../../test/cpp/glb_extension_test.cpp)
    target_include_directories(af_glb_extension_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/src/render
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(af_glb_extension_test PRIVATE afcore)
    add_test(NAME glb_extension_regression COMMAND af_glb_extension_test)

    # Camera math uses a separate translation unit because af_math.h and
    # af_render_common.h intentionally own distinct renderer/kernel math types.
    add_executable(af_camera_frustum_test
        ${CMAKE_CURRENT_SOURCE_DIR}/../../test/cpp/camera_frustum_test.cpp)
    target_include_directories(af_camera_frustum_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/src/render
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(af_camera_frustum_test PRIVATE afcore)
    add_test(NAME camera_frustum_regression COMMAND af_camera_frustum_test)

    add_executable(af_avatar_lod_test
        ${CMAKE_CURRENT_SOURCE_DIR}/../../test/cpp/avatar_lod_test.cpp)
    target_include_directories(af_avatar_lod_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/src/render
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(af_avatar_lod_test PRIVATE afcore)
    add_test(NAME avatar_lod_regression COMMAND af_avatar_lod_test)

    # Screen-space LOD selection: the measured per-level surface area and the policy that picks a
    # level from the size its triangles land on the viewport, checked against the recorded phone view.
    add_executable(af_avatar_lod_select_test
        ${CMAKE_CURRENT_SOURCE_DIR}/../../test/cpp/avatar_lod_select_test.cpp)
    target_include_directories(af_avatar_lod_select_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/src/render
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(af_avatar_lod_select_test PRIVATE afcore)
    add_test(NAME avatar_lod_select_regression COMMAND af_avatar_lod_select_test)

    add_executable(af_scene_visibility_test
        ${CMAKE_CURRENT_SOURCE_DIR}/../../test/cpp/scene_visibility_test.cpp)
    target_include_directories(af_scene_visibility_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(af_scene_visibility_test PRIVATE afcore)
    add_test(NAME scene_visibility_regression COMMAND af_scene_visibility_test)

    add_executable(af_imported_glb_pbr_test
        ${CMAKE_CURRENT_SOURCE_DIR}/../../test/cpp/imported_glb_pbr_test.cpp)
    target_include_directories(af_imported_glb_pbr_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/src/render
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(af_imported_glb_pbr_test PRIVATE afcore)
    add_test(NAME imported_glb_pbr_regression COMMAND af_imported_glb_pbr_test)

    # The importer must reject or accept every mutated file without crashing, and an accepted
    # file must never carry an index or submesh range outside its buffers.
    add_executable(af_glb_import_robustness_test
        ${CMAKE_CURRENT_SOURCE_DIR}/../../test/cpp/glb_import_robustness_test.cpp)
    target_include_directories(af_glb_import_robustness_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(af_glb_import_robustness_test PRIVATE afcore)
    add_test(NAME glb_import_robustness
        COMMAND af_glb_import_robustness_test
            ${CMAKE_CURRENT_SOURCE_DIR}/../../../../app/src/main/assets/models/female.glb 8000 1337)

    # Generates a draft avatar, exports it, imports the file into a second engine and checks that
    # the imported avatar can be animated and moves exactly as the generating engine's own rig.
    add_executable(af_animation_roundtrip_test
        ${CMAKE_CURRENT_SOURCE_DIR}/../../test/cpp/animation_roundtrip_test.cpp)
    target_include_directories(af_animation_roundtrip_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(af_animation_roundtrip_test PRIVATE afcore)
    add_test(NAME animation_roundtrip COMMAND af_animation_roundtrip_test)

    # The animation system on real data: clips, skin weights, blending and layers, retargeting
    # of a humanoid motion pack onto a generated avatar, and the face rig. The two GLB files are
    # the ones the instrumented tests open on Android.
    # The face-animation functions of forward.vert and shadow.vert are turned into C++ here, so
    # the test can run the shader's own arithmetic against the engine's. No GLES runs on a
    # build machine; without this nothing checks that hand-written GLSL until a face looks
    # wrong on a phone. The script also fails when the two shaders differ.
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(AF_REPO_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../../..)
    set(AF_GLSL_FACE_HEADER ${CMAKE_CURRENT_BINARY_DIR}/generated/af_glsl_face_generated.h)
    add_custom_command(
        OUTPUT ${AF_GLSL_FACE_HEADER}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}/generated
        COMMAND ${Python3_EXECUTABLE} -B ${AF_REPO_ROOT}/tools/shader_check/face_glsl_to_cpp.py
                ${CMAKE_CURRENT_SOURCE_DIR}/src/render/af_shaders_gl.h ${AF_GLSL_FACE_HEADER}
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/render/af_shaders_gl.h
                ${AF_REPO_ROOT}/tools/shader_check/face_glsl_to_cpp.py
        COMMENT "Face-animation GLSL of the avatar shaders as C++"
        VERBATIM)
    add_executable(af_animation_system_test
        ${CMAKE_CURRENT_SOURCE_DIR}/../../test/cpp/animation_system_test.cpp
        ${AF_GLSL_FACE_HEADER})
    target_include_directories(af_animation_system_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_BINARY_DIR}/generated)
    target_link_libraries(af_animation_system_test PRIVATE afcore)
    add_test(NAME animation_system
        COMMAND af_animation_system_test
            ${CMAKE_CURRENT_SOURCE_DIR}/../../../../app/src/androidTest/assets)

    # One prompt per hair, outfit and footwear preset must resolve to that preset.
    add_executable(af_prompt_preset_words_test
        ${CMAKE_CURRENT_SOURCE_DIR}/../../test/cpp/prompt_preset_words_test.cpp)
    target_include_directories(af_prompt_preset_words_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(af_prompt_preset_words_test PRIVATE afcore)
    add_test(NAME prompt_preset_words COMMAND af_prompt_preset_words_test)

    # Generation contract: determinism + structural completeness + self export/import round-trip,
    # including the 3D4ME clothing-fabric presets (cloth_roughness / cloth_metalness) and the rule
    # that a prompt naming no fabric leaves the exported bytes untouched. It runs the full pipeline
    # up to three times (two identical seeds to prove byte-identical output, one different seed as a
    # non-vacuity control), so it is deliberately the slowest host test and carries its own timeout.
    # Needs no external assets: it generates everything itself.
    add_executable(af_generation_contract_test
        ${CMAKE_CURRENT_SOURCE_DIR}/../../test/cpp/generation_contract_test.cpp)
    target_include_directories(af_generation_contract_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(af_generation_contract_test PRIVATE afcore)
    add_test(NAME generation_contract_regression COMMAND af_generation_contract_test)
    set_tests_properties(generation_contract_regression PROPERTIES TIMEOUT 1800)

    # Evidence probe: generates an avatar through the same sequence as the Android JNI layer and
    # measures orientation, mirror symmetry and the export/import round trip. It takes about a
    # minute, so it is built with the host tests but deliberately not registered with CTest.
    add_executable(af_host_probe
        ${CMAKE_CURRENT_SOURCE_DIR}/../../test/cpp/host_avatar_probe.cpp)
    target_include_directories(af_host_probe PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(af_host_probe PRIVATE afcore)

    # Evidence tool: imports a GLB through the engine, reports what the engine kept of it (mesh,
    # materials, joints, animations) and draws the engine's buffers with a software rasteriser.
    # Not a test and not the app's renderer; see the header of the source file.
    add_executable(af_host_render
        ${CMAKE_CURRENT_SOURCE_DIR}/../../test/cpp/host_avatar_render.cpp)
    target_include_directories(af_host_render PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(af_host_render PRIVATE afcore)

    add_executable(af_autorig_test
        ${CMAKE_CURRENT_SOURCE_DIR}/../../test/cpp/autorig_regression_test.cpp)
    target_include_directories(af_autorig_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(af_autorig_test PRIVATE afcore)
    add_test(NAME autorig_regression COMMAND af_autorig_test)

    add_executable(af_pose_ik_test
        ${CMAKE_CURRENT_SOURCE_DIR}/../../test/cpp/pose_ik_regression_test.cpp)
    target_include_directories(af_pose_ik_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(af_pose_ik_test PRIVATE afcore)
    add_test(NAME pose_ik_regression COMMAND af_pose_ik_test)

    add_executable(af_autorig_cli
        ${CMAKE_CURRENT_SOURCE_DIR}/../../test/cpp/autorig_cli.cpp)
    target_include_directories(af_autorig_cli PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(af_autorig_cli PRIVATE afcore)

    # Optional real-bundle acceptance test. CI without the separately supplied asset skips it;
    # local owners can set AF_HUMAN_KIT_BUNDLE_PATH to run the exact production decoder/ABI path.
    set(AF_HUMAN_KIT_BUNDLE_PATH
        "${AF_REPO_ROOT}/build/cc0-human-kit/af_human_kit.bin"
        CACHE FILEPATH "AFHKIT01 bundle for the optional native runtime acceptance test")
    if(EXISTS "${AF_HUMAN_KIT_BUNDLE_PATH}")
        add_executable(af_kit_runtime_test
            ${CMAKE_CURRENT_SOURCE_DIR}/../../test/cpp/af_kit_runtime_test.cpp)
        target_include_directories(af_kit_runtime_test PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
            ${CMAKE_CURRENT_SOURCE_DIR}/include)
        target_link_libraries(af_kit_runtime_test PRIVATE afcore)
        add_test(NAME afhuman_kit_runtime
            COMMAND af_kit_runtime_test
                "${AF_HUMAN_KIT_BUNDLE_PATH}"
                "${CMAKE_CURRENT_BINARY_DIR}/af_human_kit_runtime.glb")
        set_tests_properties(afhuman_kit_runtime PROPERTIES TIMEOUT 300)
    endif()
endif()

