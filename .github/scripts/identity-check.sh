#!/usr/bin/env bash
# Fail closed unless the renderer report identifies the exact APK file present in this job.
# This prevents handing out a build-only APK that differs from the binary actually tested.
set -euo pipefail

REPORT="${1:-}"
APK="${2:-app/build/outputs/apk/debug/app-debug.apk}"

echo "::group::Build, device and asset identity reported by the app"
if [[ -z "$REPORT" || ! -s "$REPORT" ]]; then
  echo "IDENTITY_CHECK failed: report '$REPORT' is missing or empty"
  exit 1
fi
if [[ ! -s "$APK" ]]; then
  echo "IDENTITY_CHECK failed: APK '$APK' is missing or empty"
  exit 1
fi

python3 - "$REPORT" <<'PY'
import json, sys
report = json.load(open(sys.argv[1], encoding="utf-8"))
build = report.get("build") or {}
if build.get("applicationId") != "com.davemega.hub":
    raise SystemExit("IDENTITY_CHECK failed: wrong or missing applicationId")
if not build.get("apkSha256") or not build.get("apkBytes"):
    raise SystemExit("IDENTITY_CHECK failed: APK identity is incomplete")
print("IDENTITY_BLOCK " + json.dumps(build, sort_keys=True))
print("IDENTITY_ASSET asset=%s assetBytes=%s assetSha256=%s" % (
    report.get("asset"), report.get("assetBytes"), report.get("assetSha256")))
PY

APP_SHA="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1])).get("build",{}).get("apkSha256",""))' "$REPORT")"
APP_BYTES="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1])).get("build",{}).get("apkBytes",""))' "$REPORT")"
FILE_SHA="$(sha256sum "$APK" | cut -d' ' -f1)"
FILE_BYTES="$(stat -c%s "$APK")"

echo "IDENTITY_CHECK apk_file=$APK apk_file_bytes=$FILE_BYTES apk_file_sha256=$FILE_SHA apk_sha256_reported_by_app=$APP_SHA apk_bytes_reported_by_app=$APP_BYTES"
if [[ "$APP_SHA" != "$FILE_SHA" || "$APP_BYTES" != "$FILE_BYTES" ]]; then
  echo "IDENTITY_CHECK failed: installed APK identity does not match the file selected for publication"
  exit 1
fi
echo "IDENTITY_CHECK match=true"
echo "::endgroup::"
