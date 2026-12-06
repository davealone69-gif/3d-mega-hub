/*
 * af_kit_loader.h -- bounded decoder for the AFHKIT01 runtime bundle.
 *
 * The bundle keeps UV-seam-split render vertices separate from the base-vertex skin and morph
 * tables. This loader expands those base-vertex records into the engine's fixed 88-byte vertex
 * stream, derives a rest skeleton and inverse-bind matrices from the embedded rig metadata, and
 * retains sparse non-native morph targets for runtime application and GLB export.
 */
#ifndef AF_KIT_LOADER_H
#define AF_KIT_LOADER_H

#include "af_mesh.h"
#include "af_rig.h"
#include "../include/afcore.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace af {

struct KitMorphDelta {
    uint32_t vertex = 0;  /* render-vertex index, after UV seam expansion */
    Vec3 delta{0, 0, 0};
};

struct KitMorphTarget {
    std::string category;
    std::string name;
    std::vector<KitMorphDelta> deltas;
};

struct KitRenderGroup {
    std::string name;
    uint32_t vertexOffset = 0;
    uint32_t vertexCount = 0;
    uint32_t indexOffset = 0;
    uint32_t indexCount = 0;
    int32_t region = 0;
    int32_t materialIndex = 0;
};

struct HumanKitAsset {
    Mesh mesh;                        /* bind/rest geometry; normals and tangents are populated */
    Rig rig;                          /* the kit's own skeleton, never silently retargeted */
    std::vector<af_vertex> vertices;  /* interleaved engine vertex stream */
    std::vector<uint32_t> indices;
    std::vector<af_submesh> submeshes;
    std::vector<af_material> materials;
    std::vector<uint32_t> baseVertexForRender;
    std::vector<KitRenderGroup> renderGroups;
    std::vector<KitMorphTarget> morphTargets;
    uint32_t baseVertexCount = 0;
    uint32_t triangleCount = 0;
};

/* Decodes and fully validates one AFHKIT01 buffer. `out` is replaced only on success. */
bool loadAfHumanKit(const uint8_t* bytes, size_t size, HumanKitAsset* out, std::string* error);

} // namespace af

#endif /* AF_KIT_LOADER_H */
