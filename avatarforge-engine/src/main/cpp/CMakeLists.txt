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
    src/af_body.cpp
    src/render/af_avatar_lod.cpp
    src/af_engine.cpp
    src/af_field.cpp
    src/af_glb.cpp
    src/af_glb_read.cpp
    src/af_hair_cards.cpp
    src/af_json.cpp
    src/af_image.cpp
    src/af_isosurface.cpp
    src/af_png.cpp
    src/af_png_decode.cpp
    src/af_prompt.cpp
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
# Runs Vulkan 1.0/1.1 first on hardware Android GPUs with automatic OpenGL ES 3.1/3.2
# fallback on software emulators or when hardware Vulkan is unavailable.
if(ANDROID)
    add_library(afrender SHARED
        src/render/af_render.cpp
        src/render/af_render_capi.cpp
        src/render/af_gl.cpp
        src/render/af_vk.cpp
        src/render/af_shaders.cpp)
    target_include_directories(afrender
        PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/src/render)
    target_compile_options(afrender PRIVATE ${AF_OPT_FLAGS} -Wall -Wextra)
    target_link_libraries(afrender PUBLIC afcore PRIVATE vulkan EGL GLESv3 android log)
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
    add_executable(af_native_sampling_test
        ${CMAKE_CURRENT_SOURCE_DIR}/../../test/cpp/native_sampling_test.cpp)
    target_include_directories(af_native_sampling_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(af_native_sampling_test PRIVATE afcore Threads::Threads)
    add_test(NAME native_sampling_regression COMMAND af_native_sampling_test)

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

    # Generated tangents are header-only, so this test needs no library beyond the standard one.
    add_executable(af_tangent_test
        ${CMAKE_CURRENT_SOURCE_DIR}/../../test/cpp/af_tangent_test.cpp)
    target_include_directories(af_tangent_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    add_test(NAME tangent_generation_regression COMMAND af_tangent_test)

    add_executable(af_normal_test
        ${CMAKE_CURRENT_SOURCE_DIR}/../../test/cpp/af_normal_test.cpp)
    target_include_directories(af_normal_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    add_test(NAME normal_generation_regression COMMAND af_normal_test)
endif()

