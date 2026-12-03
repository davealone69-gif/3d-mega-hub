// Measures what the index-only LOD saves on a real generated avatar, and what it cannot save.
#include <cstdio>
#include <cstring>
#include <vector>
#include "afcore.h"
#include "render/af_avatar_lod.h"

int main() {
    af_spec spec; std::memset(&spec, 0, sizeof spec); af_spec_init(&spec);
    spec.sex = AF_SEX_FEMALE; spec.seed = 42; spec.height_m = 1.72f; spec.age_years = 28.0f;
    af_engine* e = nullptr;
    if (af_engine_create(&spec, nullptr, &e) != AF_OK) return 1;
    af_engine_set_memory_budget(e, (uint64_t)6 << 30);
    if (af_engine_run_all(e) != AF_OK) return 2;

    const af_vertex* verts = af_engine_vertices(e);
    const uint32_t* idx = af_engine_indices(e);
    const int32_t vcount = af_engine_vertex_count(e);
    const int32_t icount = af_engine_index_count(e);
    const int32_t scount = af_engine_submesh_count(e);
    const af_submesh* subs = af_engine_submeshes(e);

    af::AvatarLodSet lod;
    const bool built = lod.build(verts, (size_t)vcount, idx, (size_t)icount, subs, (size_t)scount);
    std::printf("vertices=%d indices=%d triangles=%d submeshes=%d  lod_built=%d levels=%d\n",
                vcount, icount, icount / 3, scount, (int)built, lod.levelCount());
    for (int l = 0; l < lod.levelCount(); ++l) {
        const af::AvatarLodLevel& L = lod.level(l);
        std::printf("  LOD%d: indices=%u triangles=%u  (%.1f%% of LOD0 triangles)\n",
                    l, L.indexCount, L.indexCount / 3,
                    icount ? 100.0 * double(L.indexCount) / double(icount) : 0.0);
    }
    std::printf("vertex buffer bytes=%.1f MB (88 B/vertex) - identical at every LOD level\n",
                double(vcount) * 88.0 / (1024.0 * 1024.0));
    af_engine_destroy(e);
    return 0;
}
