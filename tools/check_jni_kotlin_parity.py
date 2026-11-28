#!/usr/bin/env python3
"""
Verify exact bidirectional JNI <-> Kotlin signature parity across every native bridge in the repo:
  - AvatarForgeEngine.NativeMethods  <-> avatarforge_jni.cpp
  - AvatarForgeSurfaceView           <-> avatarforge_renderer_jni.cpp
  - RendererTelemetry                <-> avatarforge_renderer_jni.cpp
  - GeneratedAvatarRuntimeTest       <-> generated_runtime_test_jni.cpp

Exits 0 when every Kotlin `external fun` matches its C++ `JNIEXPORT` symbol name, parameter types,
and return type in both directions; exits 1 on any mismatch.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent

BRIDGES = [
    (
        "NativeMethods",
        REPO / "avatarforge-engine/src/main/java/com/davemega/hub/avatarforge/AvatarForgeEngine.kt",
        REPO / "avatarforge-engine/src/main/cpp/avatarforge_jni.cpp",
        "Java_com_davemega_hub_avatarforge_NativeMethods_",
    ),
    (
        "AvatarForgeSurfaceView",
        REPO / "avatarforge-engine/src/main/java/com/davemega/hub/avatarforge/AvatarForgeSurfaceView.kt",
        REPO / "avatarforge-engine/src/main/cpp/avatarforge_renderer_jni.cpp",
        "Java_com_davemega_hub_avatarforge_AvatarForgeSurfaceView_",
    ),
    (
        "AvatarForgeRendererRuntime",
        REPO / "avatarforge-engine/src/main/java/com/davemega/hub/avatarforge/RendererTelemetry.kt",
        REPO / "avatarforge-engine/src/main/cpp/avatarforge_renderer_jni.cpp",
        "Java_com_davemega_hub_avatarforge_AvatarForgeRendererRuntime_",
    ),
    (
        "GeneratedAvatarRuntimeTest",
        REPO / "app/src/androidTest/java/com/davemega/hub/avatarforge/GeneratedAvatarRuntimeTest.kt",
        REPO / "avatarforge-engine/src/main/cpp/avatarforge_renderer_jni.cpp",
        "Java_com_davemega_hub_avatarforge_GeneratedAvatarRuntimeTest_",
    ),
]

ARG_TYPES = {
    "Long": "jlong",
    "Int": "jint",
    "Float": "jfloat",
    "Boolean": "jboolean",
    "Double": "jdouble",
    "Short": "jshort",
    "Byte": "jbyte",
    "Char": "jchar",
    "ByteArray": "jbyteArray",
    "ByteArray?": "jbyteArray",
    "FloatArray": "jfloatArray",
    "FloatArray?": "jfloatArray",
    "IntArray": "jintArray",
    "IntArray?": "jintArray",
    "DoubleArray": "jdoubleArray",
    "DoubleArray?": "jdoubleArray",
    "LongArray": "jlongArray",
    "LongArray?": "jlongArray",
    "String": "jstring",
    "String?": "jstring",
    "Surface": "jobject",
    "android.view.Surface": "jobject",
    "NativeCancellationToken": "jobject",
    "NativeCancellationToken?": "jobject",
    "NativeCallbacks": "jobject",
    "NativeCallbacks?": "jobject",
    "AvatarForgeEngine.GenerationCallbacks?": "jobject",
    "GenerationCallbacks?": "jobject",
    "Any?": "jobject",
}

RET_TYPES = dict(ARG_TYPES)
RET_TYPES.update(
    {
        "Unit": "void",
        "ByteArray?": "jbyteArray",
        "FloatArray?": "jfloatArray",
        "IntArray?": "jintArray",
        "LongArray?": "jlongArray",
        "Array<String>": "jobjectArray",
        "Array<String>?": "jobjectArray",
    }
)

KT_DECL = re.compile(r"external\s+fun\s+(\w+)\s*\(([^)]*)\)\s*(?::\s*([^\n{=]+))?", re.S)


def parse_kotlin(text: str) -> dict[str, tuple[list[str], str]]:
    out: dict[str, tuple[list[str], str]] = {}
    for name, raw_args, raw_ret in KT_DECL.findall(text):
        args: list[str] = []
        for part in raw_args.split(","):
            part = part.strip()
            if not part:
                continue
            kt_type = part.split(":", 1)[1].split("=", 1)[0].strip()
            if kt_type not in ARG_TYPES:
                raise SystemExit(f"Unknown Kotlin arg type '{kt_type}' on {name}")
            args.append(ARG_TYPES[kt_type])
        kt_ret = (raw_ret or "Unit").strip()
        if kt_ret not in RET_TYPES:
            raise SystemExit(f"Unknown Kotlin return type '{kt_ret}' on {name}")
        out[name] = (args, RET_TYPES[kt_ret])
    return out


def parse_cpp(text: str, prefix: str) -> dict[str, tuple[list[str], str]]:
    pattern = re.compile(
        r"JNIEXPORT\s+(\w+)\s+JNICALL\s+" + re.escape(prefix) + r"(\w+)\s*\(([^)]*)\)",
        re.S,
    )
    out: dict[str, tuple[list[str], str]] = {}
    for ret, raw_name, raw_args in pattern.findall(text):
        # Unescape JNI mangled underscores (`_1` -> `_`) if present
        name = raw_name.replace("_1", "_")
        parts = [p.strip() for p in raw_args.split(",") if p.strip()]
        native_args = parts[2:]
        arg_types = [p.split()[0] for p in native_args]
        out[name] = (arg_types, ret)
    return out


def main() -> int:
    errors: list[str] = []
    total = 0
    for label, kt_path, cpp_path, prefix in BRIDGES:
        kt_sigs = parse_kotlin(kt_path.read_text())
        cpp_sigs = parse_cpp(cpp_path.read_text(), prefix)
        for name in sorted(set(kt_sigs) | set(cpp_sigs)):
            if name not in cpp_sigs:
                errors.append(f"[{label}] Kotlin declares `{name}`, missing in {cpp_path.name}")
                continue
            if name not in kt_sigs:
                errors.append(f"[{label}] C++ exports `{name}`, missing in {kt_path.name}")
                continue
            if kt_sigs[name] != cpp_sigs[name]:
                errors.append(
                    f"[{label}] Signature mismatch on `{name}`: "
                    f"Kotlin={kt_sigs[name]} vs C++={cpp_sigs[name]}"
                )
        total += len(kt_sigs)
        print(f"OK {label}: {len(kt_sigs)} JNI method(s) matched")
    if errors:
        for err in errors:
            print(f"ERROR: {err}", file=sys.stderr)
        return 1
    print(f"ALL {total} JNI METHODS VERIFIED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
