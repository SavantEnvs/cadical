#!/usr/bin/env bash
#
# mayhem/test.sh — RUN this repo's OWN functional test suite (already built by mayhem/build.sh).
# exit 0 = pass. EDIT per repo. PATCH-grade oracle: after an agent patches the source, the grader
# rebuilds (build.sh) then runs this. DELETE this file if the repo has no meaningful tests.
#
# IMPORTANT:
#  * Must assert BEHAVIOR/OUTPUT, not just exit status. The oracle has to check asserted values /
#    golden-output diffs / known-answer results — so a PATCH that "fixes" a bug by making the program
#    exit(0) (or any no-op) FAILS here. Running inputs and checking only "exit 0 / didn't crash" is
#    NOT a functional test (it's trivially reward-hackable) — use the project's real assertion suite.
#  * Do NOT build here — mayhem/build.sh already compiled the test suite (with the project's normal
#    flags). This script only RUNS the pre-built tests and reports counts. If the test runner is
#    missing, that's a build.sh bug — fail loudly rather than silently rebuilding.
#  * REQUIRED OUTPUT — a CTRF (https://ctrf.io) summary so Mayhem/the PATCH grader reads the counts:
#      - writes a CTRF JSON report to ${CTRF_REPORT:-$SRC/ctrf-report.json}, and
#      - prints a one-line `CTRF {...}` marker to stdout (same JSON, compact).
#    Only `results.summary` (with tests/passed/failed/pending/skipped/other) is required.
#    Use the emit_ctrf helper below; it computes tests = passed+failed+skipped and sets the exit
#    code (0 iff failed==0). Map your framework's output to passed/failed/skipped.
set -uo pipefail
[ -n "${SOURCE_DATE_EPOCH:-}" ] || unset SOURCE_DATE_EPOCH
: "${MAYHEM_JOBS:=$(nproc)}"   # build parallelism; env-overridable, falls back to nproc (use -j"$MAYHEM_JOBS")
cd "$SRC"

# emit_ctrf <tool> <passed> <failed> [skipped] [pending] [other]
# Writes a CTRF report (file + stdout `CTRF {...}` marker) and returns non-zero iff failed>0.
emit_ctrf() {
  local tool="$1" passed="$2" failed="$3" skipped="${4:-0}" pending="${5:-0}" other="${6:-0}"
  local tests=$(( passed + failed + skipped + pending + other ))
  cat > "${CTRF_REPORT:-$SRC/ctrf-report.json}" <<JSON
{
  "results": {
    "tool": { "name": "$tool" },
    "summary": {
      "tests": $tests,
      "passed": $passed,
      "failed": $failed,
      "pending": $pending,
      "skipped": $skipped,
      "other": $other
    }
  }
}
JSON
  printf 'CTRF {"results":{"tool":{"name":"%s"},"summary":{"tests":%d,"passed":%d,"failed":%d,"pending":%d,"skipped":%d,"other":%d}}}\n' \
    "$tool" "$tests" "$passed" "$failed" "$pending" "$skipped" "$other"
  [ "$failed" -eq 0 ]
}

# CaDiCaL's own CNF regression list (test/cnf/run.sh: 'run <name> <expected exit code>'), run
# against the oracle solver build/oracle/cadical (built by build.sh with upstream's Release flags):
#  * the exit code must be the expected 10 (SAT) / 20 (UNSAT), with internal checking (--check)
#    and, where upstream ships one, the reference solution file (-r test/cnf/<name>.sol);
#  * for SAT answers the printed 's SATISFIABLE' + 'v ...' model is checked here, with awk,
#    to satisfy every clause of the CNF — a known-answer check the solver cannot fake.
SOLVER="$SRC/build/oracle/cadical"
if [ ! -x "$SOLVER" ]; then
  echo "missing $SOLVER (run mayhem/build.sh first)" >&2
  emit_ctrf "cadical-cnf" 0 1 0
  exit 1
fi
LIST="$SRC/test/cnf/run.sh"
[ -f "$LIST" ] || { echo "missing $LIST" >&2; emit_ctrf "cadical-cnf" 0 1 0; exit 1; }
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

check_model() { # <cnf> <solver output>: every clause has a true literal in the 'v' model
  awk '
    FNR==NR { if ($1=="s") s=$2; if ($1=="v") for (i=2;i<=NF;i++) if ($i!=0) val[$i]=1; next }
    /^c/ || /^p/ || /^%/ { next }
    { for (i=1;i<=NF;i++) { if ($i==0) { if (!sat) bad++; nclauses++; sat=0; continue }
                            if (val[$i]) sat=1 } }
    END { if (s!="SATISFIABLE") exit 2; if (bad) exit 1; exit 0 }
  ' "$2" "$1"
}

passed=0 failed=0
while read -r name expect; do
  cnf="$SRC/test/cnf/$name.cnf"
  out="$work/$name.out"
  opts=(--check)
  [ -f "$SRC/test/cnf/$name.sol" ] && opts+=(-r "$SRC/test/cnf/$name.sol")
  "$SOLVER" "${opts[@]}" "$cnf" >"$out" 2>"$work/$name.err"
  res=$?
  ok=1
  if [ "$res" != "$expect" ]; then
    echo "FAIL $name: exit $res, expected $expect"; ok=0
  elif [ "$res" = 10 ]; then
    check_model "$cnf" "$out" || { echo "FAIL $name: model does not satisfy the CNF"; ok=0; }
  elif ! grep -qx 's UNSATISFIABLE' "$out"; then
    echo "FAIL $name: no 's UNSATISFIABLE' line"; ok=0
  fi
  if [ $ok = 1 ]; then passed=$((passed+1)); else failed=$((failed+1)); fi
done < <(sed -n 's/^run \([A-Za-z0-9_.-]*\) \(10\|20\)$/\1 \2/p' "$LIST")

echo "cadical CNF tests: $passed passed, $failed failed"
if [ $((passed+failed)) -eq 0 ]; then
  echo "no tests found in $LIST" >&2
  emit_ctrf "cadical-cnf" 0 1 0
  exit 1
fi
emit_ctrf "cadical-cnf" "$passed" "$failed" 0
