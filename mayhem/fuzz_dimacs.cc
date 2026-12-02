// Fuzz CaDiCaL's DIMACS / INCCNF parser (Solver::read_dimacs, including the
// embedded 'c --option=value' comments it applies) and then the whole solver
// on the parsed formula. Built twice: plain (cadical_dimacs) and with
// -DCADICAL_FUZZ_LRAT (cadical_lrat), which turns on LRAT proof production and
// the internal LRAT proof checker so the chain-building code in
// analyze/minimize/shrink is exercised and checked.
#include "cadical.hpp"

#include <cstdint>
#include <cstdio>
#include <vector>

// Bounded search per solve() so every input finishes; limit() is the
// solver's own API for this (cadical.hpp: "conflicts", "decisions").
static const int64_t kConflicts = 2000;
static const int64_t kDecisions = 20000;

static void solve_bounded (CaDiCaL::Solver &s) {
  s.limit ("conflicts", kConflicts);
  s.limit ("decisions", kDecisions);
}

static void inspect (CaDiCaL::Solver &s, int res, int vars,
                     const std::vector<int> &assumed) {
  if (res == 10) {
    for (int v = 1; v <= vars; v++)
      (void) s.val (v);
  } else if (res == 20) {
    for (int lit : assumed)
      (void) s.failed (lit);
  }
}

extern "C" int LLVMFuzzerTestOneInput (const uint8_t *data, size_t size) {
  if (!size)
    return 0;
  FILE *f = fmemopen ((void *) data, size, "r");
  if (!f)
    return 0;
  CaDiCaL::Solver s;
  s.set ("quiet", 1);
  s.set ("check", 1); // internal witness/assumption/failed checking
#ifdef CADICAL_FUZZ_LRAT
  s.set ("lrat", 1);
  s.set ("checkproof", 2); // internal LRAT checker
#endif
  int vars = 0;
  bool incremental = false;
  std::vector<int> cubes;
  const char *err =
      s.read_dimacs (f, "<fuzz>", vars, 1, incremental, cubes);
  fclose (f);
  if (err)
    return -1;
  // Embedded 'c --verbose=...' comments may have re-enabled output; 'quiet'
  // is one of the few options set() accepts after initialization.
  s.set ("quiet", 1);
  // read_dimacs ensures VALID; solve() requires READY (a complete clause).
  if (!(s.state () & CaDiCaL::READY))
    return -1;
  if (incremental) {
    std::vector<int> assumed;
    for (int lit : cubes) {
      if (lit) {
        s.assume (lit);
        assumed.push_back (lit);
        continue;
      }
      solve_bounded (s);
      int res = s.solve ();
      inspect (s, res, vars, assumed);
      assumed.clear ();
    }
    solve_bounded (s);
    int res = s.solve ();
    inspect (s, res, vars, assumed);
  } else {
    solve_bounded (s);
    int res = s.solve ();
    inspect (s, res, vars, {});
  }
  return 0;
}
