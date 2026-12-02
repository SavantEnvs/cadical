// Fuzz CaDiCaL's incremental C++ API (cadical.hpp) with a byte-coded call
// sequence: add / assume / constrain / solve / simplify / lookahead / freeze /
// phase / val / failed / flip / fixed, with fuzzer-chosen inprocessing options
// (factor, sweep, congruence, shrink, minimize, ...). Every call is issued only
// in a state its documented contract ('require (...)' in cadical.hpp) allows,
// so a contract abort is never a harness artefact.
#include "cadical.hpp"

#include <cstdint>
#include <cstring>
#include <vector>

namespace {

struct Bytes {
  const uint8_t *p;
  size_t n;
  bool empty () const { return !n; }
  uint8_t next () {
    if (!n)
      return 0;
    n--;
    return *p++;
  }
};

const int kVars = 48; // all user variables, declared up front ('factor')

int lit_of (uint8_t b) {
  int v = 1 + (b >> 1) % kVars;
  return (b & 1) ? -v : v;
}

// Options a byte can turn on/off or set; set() clamps out-of-range values and
// ignores unknown names (cadical.hpp: "Explicit version of setting an option").
const char *const kOptions[] = {
    "factor",   "sweep",    "congruence", "shrink",  "minimize",
    "chrono",   "elim",     "vivify",     "probe",   "subsume",
    "ternary",  "decompose", "lucky",     "walk",    "backbone",
    "inprocessing", "restart", "reduce",  "otfs",    "eagersubsume",
    "fastelim", "bump",     "phase",      "stable",  "forcephase",
    "seed",     "reluctant", "transred",  "flush",   "deduplicate",
};
const size_t kNumOptions = sizeof kOptions / sizeof *kOptions;

} // namespace

extern "C" int LLVMFuzzerTestOneInput (const uint8_t *data, size_t size) {
  Bytes in{data, size};
  CaDiCaL::Solver s;
  s.set ("quiet", 1);
  s.set ("check", 1);
  // Option prelude: count, then (option index, value) pairs.
  unsigned nopts = in.next () % 8;
  bool lrat = false;
  for (unsigned i = 0; i < nopts; i++) {
    const char *name = kOptions[in.next () % kNumOptions];
    int val = (int8_t) in.next ();
    s.set (name, val);
  }
  if (in.next () & 1) {
    lrat = true;
    s.set ("lrat", 1);
    s.set ("checkproof", 2);
  }
  (void) lrat;
  s.declare_more_variables (kVars);

  std::vector<int> assumed;
  while (!in.empty ()) {
    const CaDiCaL::State st = s.state ();
    const bool ready = st & CaDiCaL::READY;
    switch (in.next () % 12) {
    case 0:
    case 1: { // add a clause (only while no constraint is half-built)
      if (st == CaDiCaL::ADDING_CONSTRAINT)
        break;
      unsigned len = in.next () % 6;
      for (unsigned i = 0; i < len; i++)
        s.add (lit_of (in.next ()));
      s.add (0);
      break;
    }
    case 2: // assume
      if (!ready)
        break;
      {
        int lit = lit_of (in.next ());
        s.assume (lit);
        assumed.push_back (lit);
      }
      break;
    case 3: { // constrain (one clause, terminated)
      if (st == CaDiCaL::ADDING)
        break;
      unsigned len = in.next () % 4;
      for (unsigned i = 0; i < len; i++)
        s.constrain (lit_of (in.next ()));
      s.constrain (0);
      break;
    }
    case 4:
    case 5: { // solve
      if (!ready)
        break;
      s.limit ("conflicts", 500);
      s.limit ("decisions", 5000);
      int res = s.solve ();
      if (res == 10) {
        for (int v = 1; v <= kVars; v++)
          (void) s.val (v);
        int lit = lit_of (in.next ());
        if (s.flippable (lit))
          (void) s.flip (lit);
      } else if (res == 20) {
        for (int lit : assumed)
          (void) s.failed (lit);
        (void) s.constraint_failed ();
      }
      assumed.clear ();
      break;
    }
    case 6: // simplify
      if (!ready)
        break;
      (void) s.simplify (1 + in.next () % 3);
      assumed.clear ();
      break;
    case 7: // lookahead
      if (!ready || st == CaDiCaL::SATISFIED || st == CaDiCaL::UNSATISFIED)
        break;
      (void) s.lookahead ();
      assumed.clear ();
      break;
    case 8: // freeze (never melted: a molten literal may not be reused)
      if (!ready)
        break;
      s.freeze (lit_of (in.next ()));
      break;
    case 9: // phase
      if (!ready)
        break;
      s.phase (lit_of (in.next ()));
      break;
    case 10: // fixed
      if (!(st & CaDiCaL::VALID))
        break;
      (void) s.fixed (lit_of (in.next ()));
      break;
    case 11: // limit-free solve of a short tail: run preprocessing rounds
      if (!ready)
        break;
      s.limit ("preprocessing", in.next () % 3);
      s.limit ("conflicts", 200);
      (void) s.solve ();
      assumed.clear ();
      break;
    }
  }
  return 0;
}
