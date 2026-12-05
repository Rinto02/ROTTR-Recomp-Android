#!/usr/bin/env bash
set -u
cd "$(git rev-parse --show-toplevel)"
pass=0; fail=0
ok(){ echo "PASS  $1"; pass=$((pass+1)); }
bad(){ echo "FAIL  $1"; fail=$((fail+1)); }
chk(){ if eval "$2" >/dev/null 2>&1; then ok "$1"; else bad "$1"; fi; }
# Key files the plan depends on
REQUIRED="CMakeLists.txt android/build.gradle android/gradlew android/run_boot.sh .github/workflows/build-android.yml tools/test_all.sh"
for f in $REQUIRED; do chk "exists: $f" "[ -e '$f' ]"; done
chk "only the project .md files" '[ "$(git ls-files | grep -iE "\.(md|markdown)$" | grep -v "^third_party/" | LC_ALL=C sort | tr "\n" " ")" = "AGENTS.md IMPLEMENTATION_STEPS.md REMAINING.md ROTTR_MASTER_PLAN.md " ]'
PLAN_MD="ROTTR_MASTER_PLAN.md"
chk "plan md present"  '[ -f "$PLAN_MD" ]'
chk "no AI-tool refs" '! git grep -Iiq -E "cod[e]x|chatgp[t]|opena[i]" -- . ":!ROTTR_MASTER_PLAN.md" ":!third_party"'
chk "no files >50MB"   '[ -z "$(git ls-files -z | xargs -0 -r du -k 2>/dev/null | awk "\$1>51200")" ]'
chk "no keystore/token" '! git ls-files | grep -Eiq "\.(jks|keystore)$|token|secret"'
chk "no game files"    '! git ls-files | grep -Eiq "\.(exe|tiger|drm|pak)$"'
for s in tools/*.sh android/*.sh; do [ -f "$s" ] && chk "syntax: $s" "bash -n '$s'"; done
# R2.4/S47: every D3D11/DXGI entry point either has a body or is a reviewed
# documented failure.
if command -v python3 >/dev/null 2>&1; then
  chk "d3d11 coverage" "python3 tools/d3d11_coverage.py"
else
  echo "SKIP  d3d11 coverage (python3 missing: D3D11/DXGI E_NOTIMPL review not run)"
fi
echo "== repo: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
