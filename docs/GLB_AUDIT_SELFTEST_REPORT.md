# GLB auditor self-test evidence

**Instrument:** [`tools/glb_audit.py`](../tools/glb_audit.py) · **Fixture generator:** [`tools/glb_audit_selftest_fixture.py`](../tools/glb_audit_selftest_fixture.py) · **Regression tests:** [`tools/test_glb_audit.py`](../tools/test_glb_audit.py)

The positive fixture is a synthetic, valid GLB—not a user asset or a realistic avatar. It deliberately omits tangent space, a portion of the AvatarForge attribute payload, hand/facial joints, most face morph targets, and texture variety. Expected result: **0 FAIL, 6 WARN, exit 0**, including gate mode. The negative-control fixture changes one JOINTS_0 value to an out-of-range index; the gate reports **S03 FAIL, exit 1**. A second negative control has normalized weights but five active influences on one vertex; the gate reports **S02 FAIL, exit 1**. The Python regression suite passes **9/9** tests.

Recreate the fixtures and captured report with:

```bash
python3 tools/glb_audit_selftest_fixture.py build/glb-audit/selftest_valid.glb
python3 tools/glb_audit.py build/glb-audit/selftest_valid.glb --gate --stride 88 --json build/glb-audit/selftest.json --md build/glb-audit/selftest.md
python3 tools/glb_audit_selftest_fixture.py build/glb-audit/selftest_bad_joint.glb --corrupt-joint-index
python3 tools/glb_audit.py build/glb-audit/selftest_bad_joint.glb --gate --stride 88
python3 tools/glb_audit_selftest_fixture.py build/glb-audit/selftest_five_influences.glb --more-than-four-influences
python3 tools/glb_audit.py build/glb-audit/selftest_five_influences.glb --gate --stride 88
python3 tools/test_glb_audit.py
```

The 88-byte reference is AvatarForge's native `af_vertex` upload layout; GLB itself does not require an interleaved 88-byte record. `G01` compares present per-vertex source attributes and accounts for the importer's default white color when `COLOR_0` is absent.

---

# Static GLB audit

- **File:** `(synthetic fixture; regenerate with the command above)`
- **Size:** 2,688 bytes
- **Result:** **PASS WITH WARNINGS** (0 FAIL, 6 WARN)
- **Scope:** static GLB inspection only; no rendering, phone, thermal, or frame-rate claim.

## Measured summary

| Metric | Value |
|---|---:|
| `nodes` | 3 |
| `meshes` | 1 |
| `primitives` | 1 |
| `vertexReferencesAcrossPrimitives` | 3 |
| `uniquePositionAccessorVertices` | 3 |
| `trianglesReferencedByPrimitives` | 1 |
| `skins` | 1 |
| `animations` | 1 |
| `materials` | 1 |
| `textures` | 1 |
| `images` | 1 |
| `runtimeAttributeSemantics` | ["JOINTS_0", "NORMAL", "POSITION", "WEIGHTS_0"] |
| `attributePayloadBytesPerPrimitive` | [44] |
| `runtimeReferenceStrideBytes` | 88 |
| `numericVertexElementsScanned` | 6 |
| `skinJointCounts` | [2] |
| `weightedVerticesChecked` | 3 |
| `weightSumsOutsideTolerance` | 0 |
| `maxActiveInfluences` | 2 |
| `influenceLimit` | 4 |
| `jointNames` | ["RigRoot", "Spine"] |
| `handFingerJointNames` | [] |
| `facialJointNames` | [] |
| `morphTargetCountMaxPerMesh` | 1 |
| `morphTargetNames` | ["blink"] |
| `animationChannels` | 1 |
| `explicitPbrMaterials` | 1 |
| `materialTextureSlots` | {"baseColor": 1, "emissive": 0, "metallicRoughness": 0, "normal": 0, "occlusion": 0} |
| `alphaModes` | {"OPAQUE": 1} |
| `imageDimensions` | [{"format": "PNG", "height": 1, "index": 0, "width": 1}] |
| `estimatedDecodedRgbaBytesNoMips` | 4 |
| `estimatedDecodedRgbaBytesWithMips` | 5 |
| `largestImageDimension` | 1 |

## Checks

| ID | Check | Status | Result |
|---|---|---|---|
| C01 | GLB container | **PASS** | Valid GLB 2.0 header and 2 aligned chunk(s); JSON parses.<br>bytes=2688<br>BIN chunks=1 |
| C02 | GLB references and import compatibility | **PASS** | 0 structural issue(s), 0 compatibility/resource note(s). |
| G01 | Mesh attributes and vertex-layout reference | **WARN** | 1 primitive(s); source-attribute payload(s)=[44] bytes/vertex; native af_vertex reference=88 bytes (COLOR_0 may default to white).<br>mesh 0 primitive 0 is missing engine-path attributes: TANGENT, TEXCOORD_0<br>This is source attribute payload, not a requirement for an interleaved GLB byteStride.<br>**Next:** For the AvatarForge renderer path, provide POSITION, NORMAL, TANGENT, TEXCOORD_0, JOINTS_0, and WEIGHTS_0; COLOR_0 is optional because the importer fills white. |
| G02 | Normals and tangent space | **WARN** | Tangent-space availability measured per primitive.<br>missing NORMAL: 0 primitive(s)<br>missing TANGENT: 1 primitive(s)<br>**Next:** Generate validated normals and tangents (including handedness) for the head/body and any normal-mapped garment or hair surfaces. |
| G03 | Finite vertex data | **PASS** | 0 non-finite position/normal/tangent element(s); 6 elements scanned. |
| G04 | Index ranges and triangle topology | **PASS** | 1 triangles estimated from primitive modes; 0 invalid index/topology issue(s). |
| S01 | Skin, joints, and inverse-bind matrices | **PASS** | skins=1; JOINTS present=True; WEIGHTS present=True; joint counts=[2]. |
| S02 | Skin-weight normalization and influence count | **PASS** | 3 weighted vertices checked; 0 sums outside tolerance; maximum active influences=2. |
| S03 | Joint-index range | **PASS** | 0 out-of-range index finding(s). |
| S04 | Hand and finger joint census | **WARN** | 0 hand/finger-like joint names; readiness target is 20+.<br>No names matched hand/finger tokens.<br>**Next:** Confirm thumb, index, middle, ring, and little-finger chains on both hands; this heuristic cannot verify anatomy or limits. |
| F01 | Facial rig census | **WARN** | 0 face-related joint names; morph targets=1; face-rig readiness accepts 5+ facial joints or 52+ morph targets.<br>No names matched jaw/eye/lip/mouth/nose/brow tokens.<br>**Next:** A morph-driven face can use few or no facial bones; review its expression/morph coverage separately. |
| F02 | Facial morph-target coverage | **WARN** | maximum morph targets on one mesh=1; target=52+; named entries=1.<br>blink<br>**Next:** For the AvatarForge face pipeline, provide mapped ARKit-compatible channels and review their actual deformation; names/count alone are insufficient. |
| A01 | Animation references and input curves | **PASS** | 1 clip(s), 1 channel(s); 0 invalid reference/curve finding(s). |
| M01 | PBR materials and map slots | **PASS** | 1 material(s); explicit PBR blocks=1; texture slots by material={'baseColor': 1, 'metallicRoughness': 0, 'normal': 0, 'occlusion': 0, 'emissive': 0}; alpha modes={'OPAQUE': 1}. |
| M02 | Texture inventory and memory estimate | **WARN** | images=1; textures=1; estimated decoded RGBA8=4 bytes without mipmaps / 5 with a full mip chain.<br>{"format": "PNG", "height": 1, "index": 0, "width": 1}<br>1 embedded image(s); photoreal-material readiness reference is 3+<br>**Next:** Count image-to-material use, choose supported GPU compression, and profile decoded/upload memory on the target device. |
| P01 | Geometry complexity budget | **PASS** | 1 triangle references / 3 unique POSITION-accessor vertices (3 primitive references); target <= 150,000 triangles.<br>Unique accessor vertex count deduplicates material-split primitives that share a POSITION accessor. Counts do not account for visibility, runtime LOD, overdraw, or draw-call cost. |

## Interpretation notes

- A warning is a readiness gap or a compatibility/performance concern, not proof that the GLB is invalid.
- The runtime layout comparison reports the bytes represented by the audited GLB attributes per vertex. It does **not** require an exporter to interleave data into an 88-byte GLB record.
- Hand/face bone census and morph-target counts are coarse indicators, not a likeness or deformation-quality score.
- A passing static audit does not establish photoreal appearance; authored anatomy, suitable texture content, renderer output, and target-device evidence still require separate review.
