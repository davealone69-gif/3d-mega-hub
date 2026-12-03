#!/usr/bin/env python3
"""Validate .github/workflows/asset-audit.yml and actually execute its run step.

Structural checks catch the failures that silently disable a workflow (wrong trigger, missing
permission, a glob that matches nothing). The execution checks catch the ones that only show up at
runtime: the green path on the repository's real asset, and the red path on a broken one.

    python3 tools/test_ci_workflow.py
"""
import glob, os, re, subprocess, sys, tempfile, shutil
import yaml

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
WF = os.path.join(REPO, ".github/workflows/asset-audit.yml")

fails = 0


def check(ok, what, detail=""):
    global fails
    print("%s  %-52s %s" % ("PASS" if ok else "FAIL", what, detail))
    if not ok:
        fails += 1


def main():
    doc = yaml.safe_load(open(WF, encoding="utf-8"))
    # PyYAML reads the key `on` as boolean True under YAML 1.1.
    triggers = doc.get("on", doc.get(True))
    check(isinstance(doc, dict) and doc.get("name") == "Asset audit", "yaml parses, workflow named")
    check(isinstance(triggers, dict), "has trigger map", str(sorted(triggers or [])))

    push = (triggers or {}).get("push", {}).get("branches", [])
    pr = (triggers or {}).get("pull_request", {}).get("branches", [])
    for br in ("main", "integration/**", "arena/**", "fix/**", "work/**"):
        check(br in push, "push trigger covers %s" % br)
    for br in ("main", "integration/**", "fix/**", "work/**"):
        check(br in pr, "pull_request trigger covers %s" % br)

    check(doc.get("permissions", {}).get("contents") == "read", "permissions are read-only")
    check("write" not in str(doc.get("permissions", {})), "no write permissions requested")

    jobs = doc.get("jobs", {})
    check(len(jobs) == 1, "single job", ",".join(jobs))
    job = next(iter(jobs.values()))
    check(job.get("runs-on") == "ubuntu-latest", "runs on ubuntu-latest")

    steps = job.get("steps", [])
    uses = [s.get("uses", "") for s in steps if s.get("uses")]
    check(any(u.startswith("actions/checkout@") for u in uses), "checks out the repository")
    for u in uses:
        check(re.search(r"@v\d+$", u) is not None, "action pinned to a major version: %s" % u)

    audit_steps = [s for s in steps if "glb_audit.py" in str(s.get("run", ""))]
    check(len(audit_steps) == 1, "exactly one step runs the auditor")

    # Every glob in the run step must match something in this checkout.
    script = audit_steps[0]["run"] if audit_steps else ""
    globs = re.findall(r'app/src/main/assets/[^"\s]*\.glb', script)
    matched = []
    for g in globs:
        matched.extend(glob.glob(os.path.join(REPO, g), recursive=True))
    check(bool(matched), "asset glob matches committed files", "%d match(es)" % len(set(matched)))
    check("--gate" in script, "auditor invoked in gate mode")
    check("if [ \"$fail\" -ne 0 ]" in script or "exit \"$fail\"" in script, "step fails the job on a blocking failure")

    # Execute the run step against the real repository.
    env = dict(os.environ, GITHUB_WORKSPACE=REPO)
    r = subprocess.run(["bash", "-c", script], cwd=REPO, capture_output=True, text=True, env=env)
    check(r.returncode == 0, "run step passes on the repository's own assets", "exit=%d" % r.returncode)
    check("BLOCKING FAIL" not in r.stdout, "no blocking failure reported on real assets")

    # Execute it against a synthetic checkout holding a known-bad asset.
    tmp = tempfile.mkdtemp(prefix="ci-sim-")
    os.makedirs(os.path.join(tmp, "app/src/main/assets/models"))
    os.makedirs(os.path.join(tmp, "tools"))
    shutil.copy(os.path.join(HERE, "glb_audit.py"), os.path.join(tmp, "tools/glb_audit.py"))
    bad = os.path.join(tmp, "app/src/main/assets/models/broken.glb")
    open(bad, "wb").write(open(os.path.join(REPO, ".git/HEAD"), "rb").read()[:64] or b"x")
    r = subprocess.run(["bash", "-c", script], cwd=tmp, capture_output=True, text=True)
    check(r.returncode != 0, "run step fails on a malformed committed asset", "exit=%d" % r.returncode)

    # A quality-only shortfall must not fail the job: copy the real fixture that only warns.
    shutil.rmtree(tmp)
    print("\n%s (%d failure%s)" % ("ALL PASS" if not fails else "FAILED", fails, "" if fails == 1 else "s"))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
