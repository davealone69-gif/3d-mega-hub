#!/usr/bin/env bash
# Port the tangent fix to every code branch head and prove, per branch, that it applies, compiles,
# changes only af_engine.cpp, and is idempotent. Creates temporary worktrees and removes them.
#
#   tools/cross_branch_check.sh
set -uo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
ENGINE_REL="avatarforge-engine/src/main/cpp/src/af_engine.cpp"
HDR_REL="avatarforge-engine/src/main/cpp/src/af_tangent.h"
printf "%-44s %-8s %-9s %-11s %-10s\n" BRANCH APPLIES COMPILES FILES_CHANGED IDEMPOTENT
for b in $(git branch -r --format='%(refname:short)' | grep -v 'origin/HEAD'); do
  short=${b#origin/}
  wt="/tmp/cb-$short"
  rm -rf "$wt"; git worktree remove --force "$wt" 2>/dev/null
  if ! git worktree add -q --detach "$wt" "$b" 2>/dev/null; then
    printf "%-44s %s\n" "$short" "worktree-failed"; continue
  fi
  [ -f "$wt/$ENGINE_REL" ] || { printf "%-44s %-8s %s\n" "$short" "-" "no engine (status shell)"; git worktree remove --force "$wt"; continue; }
  mkdir -p "$wt/tools"
  cp "$ROOT/$HDR_REL" "$wt/$HDR_REL"
  cp "$ROOT/tools/apply_tangent_fix.py" "$wt/tools/"
  (cd "$wt" && git add -A >/dev/null 2>&1)   # stage the two copies so the diff shows edits only
  if (cd "$wt" && python3 tools/apply_tangent_fix.py >/dev/null 2>&1); then applies=yes; else applies=NO; fi
  if (cd "$wt" && g++ -std=c++17 -fsyntax-only \
        -I avatarforge-engine/src/main/cpp/include \
        -I avatarforge-engine/src/main/cpp/src \
        -I avatarforge-engine/src/main/cpp/src/render \
        "$ENGINE_REL" 2>/dev/null); then compiles=yes; else compiles=NO; fi
  changed=$(cd "$wt" && git diff --name-only | wc -l)
  if (cd "$wt" && python3 tools/apply_tangent_fix.py 2>&1 | grep -q 'already patched'); then idem=yes; else idem=NO; fi
  printf "%-44s %-8s %-9s %-11s %-10s\n" "$short" "$applies" "$compiles" "$changed" "$idem"
  git worktree remove --force "$wt" 2>/dev/null
done
