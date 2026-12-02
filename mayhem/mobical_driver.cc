// mayhem/mobical_driver.cc — the 'mobical' file-input target's entry point and its API-contract
// guard.
//
// Upstream's model-based tester 'mobical' (src/mobical.cpp) replays an API trace file. With
// '--enforce-contracts' its trace reader (Reader::parse) turns most traces that break a CaDiCaL
// API precondition into a parse error (exit 1). That check is incomplete, so some traces still
// reach the library's designed contract abort ('fatal error: invalid API usage', the REQUIRE
// macros of src/contract.hpp), which is the documented reaction to API misuse (cadical.hpp,
// "[States and Transitions]": "If any of these requirements is violated the solver aborts with an
// 'API contract violation' message"), not a bug in CaDiCaL. Gaps seen in Mayhem runs:
//   - 'add' and 'constrain' interleaving: Reader::parse sets 'adding' from the current keyword
//     before it checks interleaving, so 'add 8' followed by 'constrain -1' passes and aborts in
//     Solver::constrain ("state not ready or adding constraint"), and vice versa in Solver::add;
//   - no literal check at all for 'frozen', 'phase', 'unphase' ('frozen 0' aborts);
//   - preconditions that depend on the solver's run-time state, which no trace reader can know:
//     the solve result ('lookahead' after a SATISFIED solve), molten literals ('checkfrozen'),
//     extension variables ('factor'), a connected propagator, the decision level.
//
// So this driver checks every precondition at the moment mobical calls the library, against the
// solver's own state. build.sh links mobical with '-Wl,--wrap=<symbol>' for each 'Solver' API
// member mobical calls: the call goes to __wrap_<symbol> below, which evaluates exactly the
// REQUIRE conditions that member starts with in src/solver.cpp (cited per wrapper, with the
// cadical.hpp state rule they implement), and only then calls the real member (__real_<symbol>).
// A call that breaks one rejects the trace: a message on stderr and exit status 1, the status
// mobical's own '--enforce-contracts' parse errors use. Every call that satisfies its contract
// runs unchanged, so a crash past the guard (assertion, sanitizer report, mobical's model check)
// is still a finding. The checks only read solver state; they never change it. Library-internal
// callers of a wrapped member (another object file of libcadical.a) pass through the same checks,
// which are the library's own and so never reject a call the library accepts.
//
// The solver's private 'external'/'internal' pointers are read through 'CaDiCaL::Testing', the
// friend class cadical.hpp declares for exactly this ("Access to 'internal' for testing only!").
// This file is compiled with the library's own CXXFLAGS so the internal layouts match.
// src/mobical.cpp is compiled again with '-Dmain=mobical_main'; no upstream file is modified.
// Nothing is kept between runs: each run is one process on one trace file, and the files a
// trace asks to write go to a per-process scratch directory that is removed at exit.

#include "internal.hpp"

#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unistd.h>
#include <vector>

int mobical_main (int, char **);

namespace CaDiCaL {
class Testing { // declared 'friend class Testing' in cadical.hpp
public:
  static External *ext (const Solver *s) { return s->external; }
  static Internal *in (const Solver *s) { return s->internal; }
};
} // namespace CaDiCaL

using namespace CaDiCaL;

namespace {

// --- scratch output files ---------------------------------------------------------------
// 'write_dimacs', 'write_extension' and 'trace_proof' take an output path from the trace, so a
// mutated trace could create or overwrite any file the process can write, and that file would
// outlive the input. The wrappers below hand the real member a path in a per-process scratch
// directory instead (mkdtemp under $TMPDIR, default /tmp), one file per kind, and the directory
// is removed when the process exits. The writer and proof code still run in full; only the
// destination changes. A trace reading a path ('read_dimacs', 'read_solution') is unchanged.
std::string scratch_dir;
const char *const scratch_names[] = {"dimacs", "extension", "proof"};
void remove_scratch () {
  if (scratch_dir.empty ())
    return;
  for (const char *n : scratch_names)
    unlink ((scratch_dir + "/" + n).c_str ());
  rmdir (scratch_dir.c_str ());
  scratch_dir.clear ();
}
std::string scratch_path (const char *name) {
  if (scratch_dir.empty ()) {
    const char *tmp = getenv ("TMPDIR");
    std::string tmpl = std::string (tmp && *tmp ? tmp : "/tmp") + "/mobical-XXXXXX";
    std::vector<char> buf (tmpl.begin (), tmpl.end ());
    buf.push_back (0);
    if (!mkdtemp (buf.data ())) {
      perror ("mobical_driver: mkdtemp");
      _exit (2);
    }
    scratch_dir = buf.data ();
    atexit (remove_scratch);
  }
  return scratch_dir + "/" + name;
}

[[noreturn]] void reject (const char *fn, const char *why) {
  remove_scratch ();
  fflush (stdout);
  fprintf (stderr,
           "mobical_driver: rejecting trace: '%s' would break its documented "
           "API contract (%s; cadical.hpp / REQUIRE in src/solver.cpp), which "
           "mobical's --enforce-contracts did not catch\n",
           fn, why);
  fflush (stderr);
  _exit (1);
}

#define NEED(COND, WHY) \
  do { \
    if (!(COND)) \
      reject (FN, WHY); \
  } while (0)

// contract.hpp REQUIRE_INITIALIZED: non-zero 'this', 'external' and 'internal'.
void initialized (const char *FN, const Solver *s) {
  NEED (s, "solver pointer is zero");
  NEED (Testing::ext (s), "external solver not initialized");
  NEED (Testing::in (s), "internal solver not initialized");
}
int st (const Solver *s) { return (int) s->state (); }
// contract.hpp REQUIRE_VALID_STATE / REQUIRE_READY_STATE / REQUIRE_VALID_OR_SOLVING_STATE /
// REQUIRE_READY_OR_SOLVING_STATE (cadical.hpp: READY = CONFIGURING | STEADY | SATISFIED |
// UNSATISFIED | INCONCLUSIVE, VALID = READY | ADDING | ADDING_CONSTRAINT).
void valid (const char *FN, const Solver *s) {
  initialized (FN, s);
  NEED (st (s) & VALID, "solver in invalid state");
}
void ready (const char *FN, const Solver *s) {
  valid (FN, s);
  NEED (st (s) & READY, "add/constrain incomplete (terminating zero not added)");
}
void valid_or_solving (const char *FN, const Solver *s) {
  initialized (FN, s);
  NEED (st (s) & (VALID | SOLVING), "solver neither in valid nor solving state");
}
void ready_or_solving (const char *FN, const Solver *s) {
  initialized (FN, s);
  NEED (st (s) & (READY | SOLVING), "solver neither in ready nor solving state");
}
// contract.hpp REQUIRE_VALID_LIT (cadical.hpp: "All literals have to be valid literals too,
// i.e., 32-bit integers different from 'INT_MIN'"; user literals must not be the solver's
// extension variables when 'factor' is enabled).
void valid_lit (const char *FN, const Solver *s, int lit) {
  NEED (lit && lit != INT_MIN, "invalid literal 0 or INT_MIN");
  NEED (Testing::ext (s)->is_valid_input (lit),
        "extension variable defined by the solver internally");
}
// contract.hpp REQUIRE_VALID_MOLTEN_LIT: also "can not reuse molten literal" ('checkfrozen').
void valid_molten_lit (const char *FN, const Solver *s, int lit) {
  valid_lit (FN, s, lit);
  NEED (Testing::ext (s)->check_frozen (lit), "can not reuse molten literal");
}

} // namespace

// One wrapper per Solver member mobical calls (nm -u build/mobical_lib.o). Itanium C++ ABI: a
// member function takes 'this' as its first argument (after the return slot for class results).
#define WRAP(RET, SYM, ...) \
  extern "C" RET __real_##SYM (__VA_ARGS__); \
  extern "C" RET __wrap_##SYM (__VA_ARGS__)

// --- clauses, constraints, assumptions (cadical.hpp 'add' / 'constrain' / 'assume') ---------
WRAP (void, _ZN7CaDiCaL6Solver3addEi, Solver *s, int lit) {
  const char *FN = "add";
  initialized (FN, s);
  NEED (st (s) & (READY | ADDING), "state not ready or adding"); // solver.cpp Solver::add
  if (lit) {
    valid_molten_lit (FN, s, lit);
    Internal *in = Testing::in (s);
    const int max_var = Testing::ext (s)->max_var;
    if (in->opts.factor && in->opts.factorcheck == 1)
      NEED (abs (lit) <= max_var, "undeclared variable with 'factor' and 'factorcheck'");
    if (in->opts.factorcheck == 2)
      NEED (abs (lit) <= max_var, "undeclared variable with 'factorcheck == 2'");
  }
  __real__ZN7CaDiCaL6Solver3addEi (s, lit);
}
WRAP (void, _ZN7CaDiCaL6Solver9constrainEi, Solver *s, int lit) {
  const char *FN = "constrain";
  initialized (FN, s);
  NEED (st (s) & (READY | ADDING_CONSTRAINT), "state not ready or adding constraint");
  if (lit)
    valid_molten_lit (FN, s, lit);
  __real__ZN7CaDiCaL6Solver9constrainEi (s, lit);
}
WRAP (void, _ZN7CaDiCaL6Solver6assumeEi, Solver *s, int lit) {
  const char *FN = "assume";
  ready (FN, s);
  valid_molten_lit (FN, s, lit);
  __real__ZN7CaDiCaL6Solver6assumeEi (s, lit);
}
WRAP (void, _ZN7CaDiCaL6Solver17reset_assumptionsEv, Solver *s) {
  ready ("reset_assumptions", s);
  __real__ZN7CaDiCaL6Solver17reset_assumptionsEv (s);
}

// --- solving (cadical.hpp: "Solving can only be started in the 'STEADY' or 'CONFIGURING'
// state or after the previous call to 'solve' yielded ... SOLVED") ---------------------------
WRAP (int, _ZN7CaDiCaL6Solver5solveEv, Solver *s) {
  ready ("solve", s);
  return __real__ZN7CaDiCaL6Solver5solveEv (s);
}
WRAP (int, _ZN7CaDiCaL6Solver8simplifyEi, Solver *s, int rounds) {
  const char *FN = "simplify";
  ready (FN, s);
  NEED (rounds >= 0, "negative number of simplification rounds");
  return __real__ZN7CaDiCaL6Solver8simplifyEi (s, rounds);
}
WRAP (int, _ZN7CaDiCaL6Solver9lookaheadEv, Solver *s) {
  const char *FN = "lookahead";
  ready (FN, s);
  NEED (st (s) != SATISFIED && st (s) != UNSATISFIED, "problem is already solved");
  return __real__ZN7CaDiCaL6Solver9lookaheadEv (s);
}
WRAP (Solver::CubesWithStatus, _ZN7CaDiCaL6Solver14generate_cubesEii, Solver *s, int depth,
      int min_depth) {
  const char *FN = "generate_cubes";
  ready (FN, s);
  NEED (st (s) != SATISFIED && st (s) != UNSATISFIED, "problem is already solved");
  return __real__ZN7CaDiCaL6Solver14generate_cubesEii (s, depth, min_depth);
}
WRAP (int, _ZN7CaDiCaL6Solver9propagateEv, Solver *s) {
  ready ("propagate_assumptions", s);
  return __real__ZN7CaDiCaL6Solver9propagateEv (s);
}

// --- results ("the model can only be queried through 'val' in the 'SATISFIED' state, while
// extracting failed assumptions with 'failed' only in the 'UNSATISFIED' state") -------------
WRAP (int, _ZN7CaDiCaL6Solver3valEib, Solver *s, int lit, bool dflt) {
  const char *FN = "val";
  valid (FN, s);
  valid_lit (FN, s, lit);
  NEED (st (s) == SATISFIED, "can only get value in satisfied state");
  if (!dflt)
    NEED (lit < Testing::ext (s)->max_var, "lit of undeclared variable");
  return __real__ZN7CaDiCaL6Solver3valEib (s, lit, dflt);
}
WRAP (bool, _ZN7CaDiCaL6Solver4flipEi, Solver *s, int lit) {
  const char *FN = "flip";
  valid (FN, s);
  valid_lit (FN, s, lit);
  NEED (st (s) == SATISFIED, "can only flip value in satisfied state");
  NEED (!Testing::ext (s)->propagator, "can not flip with a connected propagator");
  return __real__ZN7CaDiCaL6Solver4flipEi (s, lit);
}
WRAP (bool, _ZN7CaDiCaL6Solver9flippableEi, Solver *s, int lit) {
  const char *FN = "flippable";
  valid (FN, s);
  valid_lit (FN, s, lit);
  NEED (st (s) == SATISFIED, "can only flip value in satisfied state");
  NEED (!Testing::ext (s)->propagator, "can not flip with a connected propagator");
  return __real__ZN7CaDiCaL6Solver9flippableEi (s, lit);
}
WRAP (bool, _ZN7CaDiCaL6Solver6failedEi, Solver *s, int lit) {
  const char *FN = "failed";
  valid (FN, s);
  valid_lit (FN, s, lit);
  NEED (st (s) == UNSATISFIED, "can only get failed assumptions in unsatisfied state");
  return __real__ZN7CaDiCaL6Solver6failedEi (s, lit);
}
WRAP (void, _ZN7CaDiCaL6Solver7impliedERSt6vectorIiSaIiEE, Solver *s, std::vector<int> &v) {
  const char *FN = "implied";
  valid (FN, s);
  NEED (st (s) == INCONCLUSIVE || st (s) == SATISFIED,
        "implied literals only in unknown or satisfied state");
  __real__ZN7CaDiCaL6Solver7impliedERSt6vectorIiSaIiEE (s, v);
}
WRAP (void, _ZN7CaDiCaL6Solver8concludeEv, Solver *s) {
  const char *FN = "conclude";
  valid (FN, s);
  NEED (st (s) == UNSATISFIED || st (s) == SATISFIED || st (s) == INCONCLUSIVE,
        "can only conclude in satisfied, unsatisfied or inconclusive state");
  __real__ZN7CaDiCaL6Solver8concludeEv (s);
}
WRAP (int, _ZNK7CaDiCaL6Solver5fixedEi, const Solver *s, int lit) {
  const char *FN = "fixed";
  valid_or_solving (FN, s);
  valid_lit (FN, s, lit);
  return __real__ZNK7CaDiCaL6Solver5fixedEi (s, lit);
}

// --- phases, freezing ("Additional API calls (like 'freeze' and 'melt') ...") ---------------
WRAP (void, _ZN7CaDiCaL6Solver5phaseEi, Solver *s, int lit) {
  const char *FN = "phase";
  ready_or_solving (FN, s);
  valid_molten_lit (FN, s, lit);
  __real__ZN7CaDiCaL6Solver5phaseEi (s, lit);
}
WRAP (void, _ZN7CaDiCaL6Solver7unphaseEi, Solver *s, int lit) {
  const char *FN = "unphase";
  ready_or_solving (FN, s);
  valid_molten_lit (FN, s, lit);
  __real__ZN7CaDiCaL6Solver7unphaseEi (s, lit);
}
WRAP (void, _ZN7CaDiCaL6Solver6freezeEi, Solver *s, int lit) {
  const char *FN = "freeze";
  ready (FN, s);
  valid_molten_lit (FN, s, lit);
  __real__ZN7CaDiCaL6Solver6freezeEi (s, lit);
}
WRAP (void, _ZN7CaDiCaL6Solver4meltEi, Solver *s, int lit) {
  const char *FN = "melt";
  valid (FN, s);
  valid_molten_lit (FN, s, lit);
  NEED (Testing::ext (s)->frozen (lit), "can not melt completely melted literal");
  __real__ZN7CaDiCaL6Solver4meltEi (s, lit);
}
WRAP (bool, _ZNK7CaDiCaL6Solver6frozenEi, const Solver *s, int lit) {
  const char *FN = "frozen";
  valid (FN, s);
  valid_lit (FN, s, lit);
  return __real__ZNK7CaDiCaL6Solver6frozenEi (s, lit);
}

// --- variables ---------------------------------------------------------------------------
WRAP (int, _ZNK7CaDiCaL6Solver4varsEv, const Solver *s) {
  valid_or_solving ("vars", s);
  return __real__ZNK7CaDiCaL6Solver4varsEv (s);
}
WRAP (void, _ZN7CaDiCaL6Solver6resizeEi, Solver *s, int n) {
  valid_or_solving ("resize", s);
  __real__ZN7CaDiCaL6Solver6resizeEi (s, n);
}
WRAP (int, _ZN7CaDiCaL6Solver22declare_more_variablesEi, Solver *s, int n) {
  const char *FN = "declare_vars";
  valid_or_solving (FN, s);
  NEED (n <= INT32_MAX - Testing::ext (s)->max_var, "cannot declare more than 32-bit literals");
  return __real__ZN7CaDiCaL6Solver22declare_more_variablesEi (s, n);
}
WRAP (int, _ZN7CaDiCaL6Solver25declare_one_more_variableEv, Solver *s) {
  valid_or_solving ("declare_var", s);
  return __real__ZN7CaDiCaL6Solver25declare_one_more_variableEv (s);
}

// --- options and limits ("set ... right after initialization": CONFIGURING) ---------------
WRAP (bool, _ZN7CaDiCaL6Solver3setEPKci, Solver *s, const char *name, int val) {
  const char *FN = "set";
  valid (FN, s);
  if (strcmp (name, "log") && strcmp (name, "quiet") && strcmp (name, "report") &&
      strcmp (name, "verbose"))
    NEED (st (s) == CONFIGURING, "can only set option right after initialization");
  return __real__ZN7CaDiCaL6Solver3setEPKci (s, name, val);
}
WRAP (bool, _ZN7CaDiCaL6Solver9configureEPKc, Solver *s, const char *name) {
  const char *FN = "configure";
  valid (FN, s);
  NEED (st (s) == CONFIGURING, "can only set configuration right after initialization");
  return __real__ZN7CaDiCaL6Solver9configureEPKc (s, name);
}
WRAP (void, _ZN7CaDiCaL6Solver8optimizeEi, Solver *s, int val) {
  valid ("optimize", s);
  __real__ZN7CaDiCaL6Solver8optimizeEi (s, val);
}
WRAP (bool, _ZN7CaDiCaL6Solver5limitEPKcl, Solver *s, const char *name, int64_t val) {
  const char *FN = "limit";
  valid (FN, s);
  NEED (std::string (name) != "preprocessing" || val <= INT32_MAX,
        "preprocessing limit above INT32_MAX");
  NEED (std::string (name) != "localsearch" || val <= INT32_MAX,
        "localsearch limit above INT32_MAX");
  return __real__ZN7CaDiCaL6Solver5limitEPKcl (s, name, val);
}
WRAP (void, _ZN7CaDiCaL6Solver7optionsEv, Solver *s) {
  valid ("options", s);
  __real__ZN7CaDiCaL6Solver7optionsEv (s);
}

// --- statistics, dumping, traversal, copying, files --------------------------------------
WRAP (int, _ZNK7CaDiCaL6Solver6activeEv, const Solver *s) {
  valid ("active", s);
  return __real__ZNK7CaDiCaL6Solver6activeEv (s);
}
WRAP (int64_t, _ZNK7CaDiCaL6Solver9redundantEv, const Solver *s) {
  valid ("redundant", s);
  return __real__ZNK7CaDiCaL6Solver9redundantEv (s);
}
WRAP (int64_t, _ZNK7CaDiCaL6Solver11irredundantEv, const Solver *s) {
  valid ("irredundant", s);
  return __real__ZNK7CaDiCaL6Solver11irredundantEv (s);
}
WRAP (void, _ZN7CaDiCaL6Solver10statisticsEv, Solver *s) {
  valid_or_solving ("stats", s);
  __real__ZN7CaDiCaL6Solver10statisticsEv (s);
}
WRAP (void, _ZN7CaDiCaL6Solver8dump_cnfEv, Solver *s) {
  initialized ("dump", s);
  __real__ZN7CaDiCaL6Solver8dump_cnfEv (s);
}
WRAP (bool, _ZNK7CaDiCaL6Solver16traverse_clausesERNS_14ClauseIteratorE, const Solver *s,
      ClauseIterator &it) {
  valid ("traverse_clauses", s);
  return __real__ZNK7CaDiCaL6Solver16traverse_clausesERNS_14ClauseIteratorE (s, it);
}
WRAP (bool, _ZNK7CaDiCaL6Solver19traverse_constraintERNS_14ClauseIteratorE, const Solver *s,
      ClauseIterator &it) {
  valid ("traverse_constraint", s);
  return __real__ZNK7CaDiCaL6Solver19traverse_constraintERNS_14ClauseIteratorE (s, it);
}
WRAP (bool, _ZNK7CaDiCaL6Solver26traverse_witnesses_forwardERNS_15WitnessIteratorE,
      const Solver *s, WitnessIterator &it) {
  valid ("traverse_witnesses_forward", s);
  return __real__ZNK7CaDiCaL6Solver26traverse_witnesses_forwardERNS_15WitnessIteratorE (s, it);
}
WRAP (bool, _ZNK7CaDiCaL6Solver27traverse_witnesses_backwardERNS_15WitnessIteratorE,
      const Solver *s, WitnessIterator &it) {
  valid ("traverse_witnesses_backward", s);
  return __real__ZNK7CaDiCaL6Solver27traverse_witnesses_backwardERNS_15WitnessIteratorE (s,
                                                                                         it);
}
WRAP (void, _ZNK7CaDiCaL6Solver4copyERS0_, const Solver *s, Solver &other) {
  const char *FN = "copy";
  ready (FN, s);
  NEED (other.state () & CONFIGURING, "target solver already modified");
  __real__ZNK7CaDiCaL6Solver4copyERS0_ (s, other);
}
WRAP (const char *, _ZN7CaDiCaL6Solver12write_dimacsEPKci, Solver *s, const char *path,
      int min_max_var) {
  ready ("write_dimacs", s);
  (void) path; // the trace's path; written to the scratch file instead (see scratch_path)
  return __real__ZN7CaDiCaL6Solver12write_dimacsEPKci (
      s, scratch_path ("dimacs").c_str (), min_max_var);
}
WRAP (const char *, _ZN7CaDiCaL6Solver15write_extensionEPKc, Solver *s, const char *path) {
  valid ("write_extension", s);
  (void) path; // written to the scratch file instead (see scratch_path)
  return __real__ZN7CaDiCaL6Solver15write_extensionEPKc (
      s, scratch_path ("extension").c_str ());
}
WRAP (const char *, _ZN7CaDiCaL6Solver11read_dimacsEPKcRii, Solver *s, const char *path,
      int &vars, int strict) {
  const char *FN = "read_dimacs";
  valid (FN, s);
  NEED (st (s) == CONFIGURING, "can only read DIMACS file right after initialization");
  return __real__ZN7CaDiCaL6Solver11read_dimacsEPKcRii (s, path, vars, strict);
}
WRAP (const char *, _ZN7CaDiCaL6Solver13read_solutionEPKc, Solver *s, const char *path) {
  valid ("read_solution", s);
  return __real__ZN7CaDiCaL6Solver13read_solutionEPKc (s, path);
}

// --- proof tracing ("trace_proof" only right after initialization) ------------------------
static bool proof_open (const Solver *s) {
  const auto &t = Testing::in (s)->file_tracers;
  return !t.empty () && !t.back ()->closed ();
}
WRAP (bool, _ZN7CaDiCaL6Solver11trace_proofEPKc, Solver *s, const char *path) {
  const char *FN = "trace_proof";
  valid (FN, s);
  NEED (st (s) == CONFIGURING, "can only start proof tracing right after initialization");
  NEED (Testing::in (s)->file_tracers.empty () || proof_open (s), "proof trace already closed");
  (void) path; // written to the scratch file instead (see scratch_path)
  return __real__ZN7CaDiCaL6Solver11trace_proofEPKc (s, scratch_path ("proof").c_str ());
}
WRAP (void, _ZN7CaDiCaL6Solver17flush_proof_traceEb, Solver *s, bool print) {
  const char *FN = "flush_proof_trace";
  valid (FN, s);
  NEED (proof_open (s), "proof is not traced or trace already closed");
  __real__ZN7CaDiCaL6Solver17flush_proof_traceEb (s, print);
}
WRAP (void, _ZN7CaDiCaL6Solver17close_proof_traceEb, Solver *s, bool print) {
  const char *FN = "close_proof_trace";
  valid (FN, s);
  NEED (proof_open (s), "proof is not traced or trace already closed");
  __real__ZN7CaDiCaL6Solver17close_proof_traceEb (s, print);
}

// --- listeners and the external propagator (IPASIR-UP) -----------------------------------
WRAP (void, _ZN7CaDiCaL6Solver22connect_fixed_listenerEPNS_23FixedAssignmentListenerE,
      Solver *s, FixedAssignmentListener *l) {
  const char *FN = "connect_fixed_listener";
  valid (FN, s);
  NEED (l, "can not connect zero fixed listener");
  __real__ZN7CaDiCaL6Solver22connect_fixed_listenerEPNS_23FixedAssignmentListenerE (s, l);
}
WRAP (void, _ZN7CaDiCaL6Solver25disconnect_fixed_listenerEv, Solver *s) {
  valid ("disconnect_fixed_listener", s);
  __real__ZN7CaDiCaL6Solver25disconnect_fixed_listenerEv (s);
}
WRAP (void, _ZN7CaDiCaL6Solver27connect_external_propagatorEPNS_18ExternalPropagatorE,
      Solver *s, ExternalPropagator *p) {
  const char *FN = "connect";
  ready (FN, s);
  NEED (p, "can not connect zero propagator");
  NEED (!Testing::ext (s)->propagator, "can not connect more than one propagator");
  __real__ZN7CaDiCaL6Solver27connect_external_propagatorEPNS_18ExternalPropagatorE (s, p);
}
WRAP (void, _ZN7CaDiCaL6Solver30disconnect_external_propagatorEv, Solver *s) {
  const char *FN = "disconnect";
  ready (FN, s);
  NEED (Testing::ext (s)->propagator, "no connected propagator");
  __real__ZN7CaDiCaL6Solver30disconnect_external_propagatorEv (s);
}
WRAP (void, _ZN7CaDiCaL6Solver16add_observed_varEi, Solver *s, int lit) {
  const char *FN = "observe";
  valid_or_solving (FN, s);
  valid_molten_lit (FN, s, lit);
  External *e = Testing::ext (s);
  NEED (e->propagator, "can not observe variables without a connected propagator");
  NEED (abs (lit) > e->max_var ||
            (!e->marked (e->witness, abs (lit)) && !e->marked (e->witness, -abs (lit))),
        "only clean variables are allowed to be observed");
  __real__ZN7CaDiCaL6Solver16add_observed_varEi (s, lit);
}
WRAP (void, _ZN7CaDiCaL6Solver19remove_observed_varEi, Solver *s, int lit) {
  const char *FN = "unobserve";
  valid_or_solving (FN, s);
  valid_lit (FN, s, lit);
  External *e = Testing::ext (s);
  Internal *in = Testing::in (s);
  NEED (e->propagator, "can not unobserve variables without a connected propagator");
  NEED (!in->level || e->fixed (lit) || !e->observed (lit) || !e->current_val (lit) ||
            !in->conflict,
        "can not unobserve assigned variable during conflict analysis");
  __real__ZN7CaDiCaL6Solver19remove_observed_varEi (s, lit);
}
WRAP (void, _ZN7CaDiCaL6Solver19reset_observed_varsEv, Solver *s) {
  const char *FN = "reset_observed";
  valid_or_solving (FN, s);
  NEED (Testing::ext (s)->propagator, "no connected propagator");
  __real__ZN7CaDiCaL6Solver19reset_observed_varsEv (s);
}
WRAP (bool, _ZN7CaDiCaL6Solver8observedEi, Solver *s, int lit) {
  const char *FN = "observed";
  valid_or_solving (FN, s);
  valid_lit (FN, s, lit);
  return __real__ZN7CaDiCaL6Solver8observedEi (s, lit);
}
WRAP (bool, _ZN7CaDiCaL6Solver10is_witnessEi, Solver *s, int lit) {
  const char *FN = "is_witness";
  valid_or_solving (FN, s);
  valid_lit (FN, s, lit);
  return __real__ZN7CaDiCaL6Solver10is_witnessEi (s, lit);
}
WRAP (bool, _ZN7CaDiCaL6Solver11is_decisionEi, Solver *s, int lit) {
  const char *FN = "is_decision";
  valid_or_solving (FN, s);
  valid_lit (FN, s, lit);
  return __real__ZN7CaDiCaL6Solver11is_decisionEi (s, lit);
}
WRAP (void, _ZN7CaDiCaL6Solver15force_backtrackEi, Solver *s, int level) {
  const char *FN = "force_backtrack";
  initialized (FN, s);
  Internal *in = Testing::in (s);
  NEED (st (s) == SOLVING, "can not force backtrack outside of solving");
  NEED (Testing::ext (s)->propagator, "no connected propagator");
  NEED (in->forced_backt_allowed, "not allowed to force backtrack in that state");
  NEED (level >= 0 && level < in->level, "target level not in [0, current level)");
  __real__ZN7CaDiCaL6Solver15force_backtrackEi (s, level);
}
WRAP (bool, _ZN7CaDiCaL6Solver14force_unassignEi, Solver *s, int lit) {
  const char *FN = "force_unassign";
  initialized (FN, s);
  NEED (st (s) == SOLVING, "can not force unassign outside of solving");
  NEED (Testing::ext (s)->propagator, "no connected propagator");
  valid_lit (FN, s, lit);
  NEED (Testing::ext (s)->observed (lit), "can only force unassign observed variables");
  NEED (!Testing::in (s)->force_no_backtrack, "can not force unassign during conflict analysis");
  return __real__ZN7CaDiCaL6Solver14force_unassignEi (s, lit);
}

int main (int argc, char **argv) { return mobical_main (argc, argv); }
