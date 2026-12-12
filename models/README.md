# 3D model files

The GLB could not be committed by the Creao GitHub connector: the tool only
accepts text content and base64-encodes it internally, so binary files get
stored as base64 text rather than valid glTF binaries.

## How to add the model

Drag `character_head.glb` into this folder on github.com — the web uploader
handles binary correctly. For files over 100 MB, use Git LFS.

## The asset

- `character_head.glb` — glTF 2.0 binary, static head + neck bust
- 117,443 triangles, 59,520 vertices, 88 primitives
- 9 materials: Skin, Sclera, Iris, Pupil, Caruncle, Brow, Mouth, Lips, Hair
- 7 embedded textures (skin albedo/roughness/normal, hair maps, iris)
- Ambient occlusion baked into COLOR_0 on 80 primitives
- Metres, Y-up, +Z forward. No rig, no animations.

## Web version

`character_head_web.glb` (686 KB, 34k tris, JPEG textures) is the lightweight
build for browser viewing — same geometry, lower tessellation, smaller maps.