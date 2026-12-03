#!/usr/bin/env python3
"""Swap a GLB's PNG textures for KTX2/Basis and declare KHR_texture_basisu.

    python3 tools/glb_textures_to_ktx2.py in.glb out.glb --ktx2-dir DIR [--required]

Images are matched by index: 0.png -> 0.ktx2, and so on. Every non-image bufferView is preserved
byte-for-byte; only the images, their bufferViews and the texture extension list change.

The result is smaller but NOT loadable by an engine without a Basis Universal decoder - that is a
runtime decision, not a packaging one, so the tool says so on stdout.
"""
import argparse, json, os, struct, sys

def read_glb(path):
    d = open(path, "rb").read()
    magic, ver, total = struct.unpack_from("<4sII", d, 0)
    if magic != b"glTF" or ver != 2:
        raise ValueError("not a GLB 2.0")
    off, js, binc = 12, None, b""
    while off < min(total, len(d)):
        clen, ctype = struct.unpack_from("<II", d, off)
        chunk = d[off + 8: off + 8 + clen]
        if ctype == 0x4E4F534A:
            js = json.loads(chunk.decode())
        elif ctype == 0x004E4942:
            binc = chunk
        off += 8 + clen + ((4 - clen % 4) % 4 if clen % 4 else 0)
    return js, binc


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("src"); ap.add_argument("dst")
    ap.add_argument("--ktx2-dir", required=True)
    ap.add_argument("--required", action="store_true", help="declare the extension as required")
    a = ap.parse_args()

    g, binc = read_glb(a.src)
    images = g.get("images", [])
    if not images:
        print("no images in this GLB"); return 1

    ktx_paths = {}
    for i in range(len(images)):
        p = os.path.join(a.ktx2_dir, "%d.ktx2" % i)
        if not os.path.isfile(p):
            print("missing %s (expected one ktx2 per image, numbered by image index)" % p); return 1
        ktx_paths[i] = p

    image_views = {im["bufferView"] for im in images if "bufferView" in im}
    # rebuild the binary chunk: every non-image view verbatim, then the KTX2 payloads
    out = bytearray()
    new_views = []
    remap = {}
    for vi, bv in enumerate(g["bufferViews"]):
        if vi in image_views:
            new_views.append(None)
            continue
        start = bv.get("byteOffset", 0)
        raw = binc[start:start + bv["byteLength"]]
        while len(out) % 4:
            out.append(0)
        nv = dict(bv); nv["byteOffset"] = len(out)
        out.extend(raw)
        new_views.append(nv)
    for i, im in enumerate(images):
        while len(out) % 4:
            out.append(0)
        data = open(ktx_paths[i], "rb").read()
        bv = {"buffer": 0, "byteOffset": len(out), "byteLength": len(data)}
        out.extend(data)
        new_views[im["bufferView"]] = bv
        im["bufferView"] = im["bufferView"]  # same index, new view object
        im["mimeType"] = "image/ktx2"
        if "name" in im:
            im["name"] = im["name"]

    for vi, bv in enumerate(new_views):
        if bv is not None:
            g["bufferViews"][vi] = bv

    ext = "KHR_texture_basisu"
    g.setdefault("extensionsUsed", [])
    if ext not in g["extensionsUsed"]:
        g["extensionsUsed"].append(ext)
    if a.required:
        g.setdefault("extensionsRequired", [])
        if ext not in g["extensionsRequired"]:
            g["extensionsRequired"].append(ext)
    for ti, tex in enumerate(g.get("textures", [])):
        src = tex.get("source")
        if src is not None:
            tex.setdefault("extensions", {})[ext] = {"source": src}

    g["buffers"] = [{"byteLength": len(out)}]
    js = json.dumps(g, separators=(",", ":")).encode()
    js += b" " * ((4 - len(js) % 4) % 4)
    body = bytes(out) + b"\x00" * ((4 - len(out) % 4) % 4)
    blob = struct.pack("<4sII", b"glTF", 2, 12 + 8 + len(js) + 8 + len(body))
    blob += struct.pack("<II", len(js), 0x4E4F534A) + js
    blob += struct.pack("<II", len(body), 0x004E4942) + body
    open(a.dst, "wb").write(blob)
    print("wrote %s (%.2f MB, was %.2f MB)" % (a.dst, len(blob) / 1048576, os.path.getsize(a.src) / 1048576))
    print("NOTE: this file needs a Basis Universal decoder at runtime; the current engine has none.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
