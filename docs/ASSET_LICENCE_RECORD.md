# Asset licence record — template and current entries

**Purpose:** one file per candidate asset, filled before any asset is used in a build or a demo.
"CC0 kit" is a shorthand, not a licence. Every component is a separate claim.

## Template (copy per asset)

```
asset:            <human-readable name>
component:        <base mesh | topology/targets | weights | textures | hair | garments | eyes/teeth | sample content>
source repo:      <url>
source version:   <tag / release / wheel filename>
commit or SHA:    <exact identifier>
licence:          <SPDX id, e.g. CC0-1.0, Apache-2.0>
attribution:      <exact text required, or "none required">
redistribution:   <permitted? on what terms?>
commercial use:   <permitted? restrictions?>
notice files:     <paths of NOTICE/LICENSE retained in this repo>
verified by:      <who, when, how (link or command)>
```

## Current entries

### MPFB2 — MakeHuman Community

| Field | Value |
|---|---|
| Components | topology, UVs, helper meshes, macro/anatomical morph targets, rig weights |
| Licence | **CC0-1.0** (public-domain dedication) |
| Attribution | none required |
| Verified by | compiler header `tools/compile_cc0_human_kit.py` lines 7-11; project documentation |
| Status | recorded, **not** independently confirmed against upstream release files |

### NAVER Labs Europe `anny`

| Field | Value |
|---|---|
| Components | differentiable anthropometry; the 52 ARKit `faceunits01` packaging |
| Licence | **Apache-2.0** |
| Attribution | **required** — Apache-2.0 §4: retain NOTICE, state changes |
| Status | recorded, **not** independently confirmed; **no NOTICE file committed yet** |

### Hair and garments

| Field | Value |
|---|---|
| Components | any hair mesh, card set, or outfit used to cover the base body |
| Licence | **unresolved — no candidate selected** |
| Status | `MISSING`. The kit is currently a nude base mesh; coverage assets are still unsourced |

### Textures produced by the compiler

| Field | Value |
|---|---|
| Components | the five baked maps written into the export |
| Licence | derived from the geometry licence if generated from MPFB2 data only; **re-check** if any input map is imported |
| Status | `UNVERIFIED` |

## Rules that this file enforces

1. No asset enters a demo or build with a blank `licence`, `attribution` or `verified by` field.
2. Apache-2.0 components carry a committed NOTICE; CC0 components do not need one but the record must
   say so explicitly.
3. A style reference (an image used to steer a look) is not an asset and never satisfies a geometry or
   texture requirement.
4. Re-verify on any version bump: a licence claim is attached to a specific version and SHA, not to a
   project name.
