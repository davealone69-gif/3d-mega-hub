/*
 * autorig_cli.cpp -- command-line humanoid auto-rigger using AvatarForge's native C++ kernel.
 *
 * Usage: af_autorig_cli <input.glb> <output_rigged.glb>
 */
#include "afcore.h"

#include <cstdio>

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "Usage: %s <input.glb> <output_rigged.glb>\n", argv[0]);
        return 2;
    }
    af_spec spec{};
    af_spec_init(&spec);
    af_engine* eng = nullptr;
    if (af_engine_create(&spec, nullptr, &eng) != AF_OK || !eng) {
        std::fprintf(stderr, "af_engine_create failed\n");
        return 1;
    }
    if (af_engine_import_glb(eng, argv[1]) != AF_OK) {
        std::fprintf(stderr, "import failed: %s\n", af_engine_last_error(eng));
        af_engine_destroy(eng);
        return 1;
    }
    af_autorig_report rep{};
    if (af_engine_autorig(eng, &rep) != AF_OK) {
        std::fprintf(stderr, "autorig failed: %s\n", af_engine_last_error(eng));
        af_engine_destroy(eng);
        return 1;
    }
    char reportBuf[2048] = {};
    if (af_engine_apply_clip(eng, AF_CLIP_REST, 0.0f) != AF_OK ||
        af_engine_validate_deformed_mesh(eng, reportBuf, sizeof(reportBuf)) != AF_OK) {
        std::fprintf(stderr, "validation failed: %s\n", reportBuf);
        af_engine_destroy(eng);
        return 1;
    }
    if (af_engine_export_glb(eng, argv[2]) != AF_OK) {
        std::fprintf(stderr, "export failed: %s\n", af_engine_last_error(eng));
        af_engine_destroy(eng);
        return 1;
    }
    af_stats st{};
    af_engine_stats(eng, &st);
    std::printf("Auto-rigged %s -> %s\n"
                "  Pose: %s (arm angles L=%.1f deg, R=%.1f deg)\n"
                "  Height: %.3f m (scale %.3fx, flippedZ=%d, zUpConverted=%d)\n"
                "  Geometry: %d verts, %d tris, %d submeshes\n"
                "  Rig: %d joints, %d animations baked\n",
                argv[1], argv[2], rep.pose_label, rep.left_arm_angle_deg, rep.right_arm_angle_deg,
                rep.detected_height_m, rep.applied_scale, rep.flipped_facing_z, rep.converted_z_up,
                st.vertex_count, st.triangle_count, st.submesh_count, rep.joint_count, rep.animation_count);
    af_engine_destroy(eng);
    return 0;
}
