#include "../src/effect_check.h"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace zeno::stage0::semantic;

class TestFailure : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

void expect(bool condition, std::string_view message) {
  if (!condition)
    throw TestFailure(std::string(message));
}

EffectFunction definition(std::string name, EffectFacts effects = {},
                          EffectRequirements requirements = {},
                          std::uint64_t offset = 0) {
  return {std::move(name), EffectFunctionKind::Definition, effects,
          requirements, ExternalEffectSummary::Unknown,
          {"EffectCheckTest.zn", offset}};
}

EffectFunction external(std::string name, ExternalEffectSummary summary,
                        EffectFacts effects = {}) {
  return {std::move(name), EffectFunctionKind::External, effects, {}, summary,
          {"extern.h", 0}};
}

EffectFunction interfaceMethod(std::string name,
                               std::optional<EffectFacts> may = std::nullopt,
                               EffectRequirements requirements = {},
                               std::uint64_t offset = 0) {
  return {std::move(name), EffectFunctionKind::InterfaceMethod, {}, requirements,
          ExternalEffectSummary::Unknown, {"EffectCheckTest.zn", offset}, may};
}

EffectFunction mayExternal(std::string name, EffectFacts bound) {
  return {std::move(name), EffectFunctionKind::External, {}, {},
          ExternalEffectSummary::DeclaredEffects, {"extern.h", 0}, bound};
}

bool hasDiagnostic(const EffectCheckResult &result,
                   EffectDiagnosticCode code,
                   std::string_view function = {}) {
  return std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
                     [&](const auto &diagnostic) {
                       return diagnostic.code == code &&
                              (function.empty() ||
                               diagnostic.function == function);
                     });
}

std::size_t diagnosticCount(const EffectCheckResult &result,
                            EffectDiagnosticCode code) {
  return static_cast<std::size_t>(std::count_if(
      result.diagnostics.begin(), result.diagnostics.end(),
      [&](const auto &diagnostic) { return diagnostic.code == code; }));
}

const EffectFunctionSummary &summary(const EffectCheckResult &result,
                                     std::string_view function) {
  const auto found =
      std::find_if(result.functions.begin(), result.functions.end(),
                   [&](const auto &item) { return item.function == function; });
  if (found == result.functions.end())
    throw TestFailure("missing effect summary");
  return *found;
}

void testDirectAndTransitiveCalls() {
  const auto result = checkEffects(
      {{definition("direct", {}, {.noPanic = true}, 10),
        definition("middle", {}, {}, 20),
        definition("root", {}, {.noAlloc = true}, 30),
        definition("panic_leaf", {.mayPanic = true}),
        definition("alloc_leaf", {.mayAllocate = true})},
       {{"direct", "panic_leaf", {}},
        {"root", "middle", {}},
        {"middle", "alloc_leaf", {}}}});

  expect(result.diagnostics.size() == 2,
         "direct and transitive violations should both be diagnosed");
  expect(result.diagnostics[0].function == "direct" &&
             result.diagnostics[0].callPath ==
                 std::vector<std::string>({"direct", "panic_leaf"}),
         "direct panic path should identify the effect source");
  expect(result.diagnostics[1].function == "root" &&
             result.diagnostics[1].callPath ==
                 std::vector<std::string>({"root", "middle", "alloc_leaf"}),
         "transitive allocation path should include every call");
  expect(summary(result, "middle").transitiveEffects.mayAllocate,
         "callee effects should propagate to intermediate functions");
}

void testRecursiveSccPropagation() {
  const auto result = checkEffects(
      {{definition("alpha", {}, {.noPanic = true}), definition("beta"),
        definition("gamma", {.mayPanic = true})},
       {{"alpha", "beta", {}}, {"beta", "alpha", {}},
        {"beta", "gamma", {}}}});

  expect(result.diagnostics.size() == 1,
         "an effect reachable from a recursive SCC should be diagnosed");
  expect(summary(result, "alpha").stronglyConnectedComponent ==
             summary(result, "beta").stronglyConnectedComponent,
         "mutually recursive functions should share one SCC");
  expect(result.diagnostics.front().callPath ==
             std::vector<std::string>({"alpha", "beta", "gamma"}),
         "recursive propagation should retain a finite witness path");
}

void testUnknownAndProvenPureExternals() {
  const auto result = checkEffects(
      {{definition("unknown_root", {}, {.noPanic = true, .noAlloc = true}, 1),
        definition("pure_root", {}, {.noPanic = true, .noAlloc = true}, 2),
        external("pure_clock", ExternalEffectSummary::ProvenNoEffect)},
       {{"unknown_root", "opaque_ffi", {}},
        {"pure_root", "pure_clock", {}}}});

  expect(result.diagnostics.size() == 2,
         "unknown extern should conservatively violate both requirements");
  expect(result.diagnostics[0].function == "unknown_root" &&
             result.diagnostics[0].callPath.back() == "opaque_ffi" &&
             result.diagnostics[1].callPath.back() == "opaque_ffi",
         "unknown extern diagnostics should point at the synthetic callee");
  expect(!summary(result, "pure_root").transitiveEffects.mayPanic &&
             !summary(result, "pure_root").transitiveEffects.mayAllocate,
         "explicitly proven no-effect extern should be accepted");
}

void testStableDiagnosticsAndLexicalShortestPaths() {
  EffectCheckInput ordered{
      {definition("z_root", {}, {.noPanic = true}, 30),
       definition("a_root", {}, {.noAlloc = true}, 10),
       definition("left"), definition("right"),
       definition("panic", {.mayPanic = true}),
       definition("alloc", {.mayAllocate = true})},
      {{"z_root", "right", {}}, {"z_root", "left", {}},
       {"right", "panic", {}},  {"left", "panic", {}},
       {"a_root", "alloc", {}}}};
  auto shuffled = ordered;
  std::reverse(shuffled.functions.begin(), shuffled.functions.end());
  std::reverse(shuffled.calls.begin(), shuffled.calls.end());

  const auto first = checkEffects(ordered);
  const auto second = checkEffects(shuffled);
  expect(first.functions == second.functions &&
             first.diagnostics == second.diagnostics,
         "input order must not affect summaries or diagnostics");
  expect(first.diagnostics.size() == 2 &&
             first.diagnostics[0].function == "a_root" &&
             first.diagnostics[1].function == "z_root",
         "diagnostics should sort by source location before function name");
  expect(first.diagnostics[1].callPath ==
             std::vector<std::string>({"z_root", "left", "panic"}),
         "equal-length witnesses should choose the lexical call path");
}

void testFullEffectKindsAndRequirements() {
  const auto result = checkEffects(
      {{definition("io_leaf", {.mayIo = true}, {}, 1),
        definition("block_leaf", {.mayBlock = true}, {}, 2),
        definition("state_leaf", {.mayState = true}, {}, 3),
        definition("sync_leaf", {.maySync = true}, {}, 4),
        definition("pure_root", {}, {.pure = true}, 10),
        definition("blocked_root", {}, {.noBlock = true}, 20),
        definition("alloc_only", {}, {.noAlloc = true}, 30),
        definition("sync_root", {}, {.pure = true}, 40)},
       {{"pure_root", "io_leaf", {}},
        {"pure_root", "state_leaf", {}},
        {"blocked_root", "block_leaf", {}},
        {"alloc_only", "state_leaf", {}},
        {"sync_root", "sync_leaf", {}}}});

  expect(diagnosticCount(result, EffectDiagnosticCode::PureViolation) == 3,
         "pure must reject IO, State and Sync effects with witnesses");
  expect(hasDiagnostic(result, EffectDiagnosticCode::PureViolation,
                       "pure_root") &&
             hasDiagnostic(result, EffectDiagnosticCode::PureViolation,
                           "sync_root"),
         "pure violations must retain the constrained function");
  expect(hasDiagnostic(result, EffectDiagnosticCode::NoBlockViolation,
                       "blocked_root"),
         "@NoBlock must reject transitive blocking calls");
  expect(!hasDiagnostic(result, EffectDiagnosticCode::NoAllocViolation,
                        "alloc_only"),
         "State without Alloc must satisfy @NoAlloc");
  const auto &pure = summary(result, "pure_root").transitiveEffects;
  expect(pure.mayIo && pure.mayState && !pure.mayAllocate,
         "full effect facts must propagate IO and State independently");
  expect(effectKindName(EffectKind::MayIo) == "IO" &&
             parseEffectKind("Block") == EffectKind::MayBlock &&
             !parseEffectKind("Unknown").has_value(),
         "effect names must round-trip deterministically");
  expect(effectDiagnosticErrorCode(EffectDiagnosticCode::NoAllocViolation) ==
                 "E0305" &&
             effectDiagnosticErrorCode(
                 EffectDiagnosticCode::NoPanicViolation) == "E0306" &&
             effectDiagnosticErrorCode(EffectDiagnosticCode::PureViolation) ==
                 "E0307" &&
             effectDiagnosticErrorCode(
                 EffectDiagnosticCode::NoBlockViolation) == "E0308" &&
             effectDiagnosticErrorCode(
                 EffectDiagnosticCode::InterfaceEffectViolation) == "E0313" &&
             effectDiagnosticErrorCode(EffectDiagnosticCode::InvalidMayTarget) ==
                 "E0310",
         "effect diagnostics must map to frozen error codes");
}

void testMayClosedWorldAndInterfaceImplementations() {
  EffectFacts ioBound{.mayIo = true};
  const auto result = checkEffects(
      {{interfaceMethod("Logger.log", std::nullopt, {}, 10),
        interfaceMethod("Writer.write", ioBound, {}, 20),
        definition("relay", {}, {.pure = true}, 30),
        definition("sender", {}, {.noAlloc = true}, 40),
        definition("Console.log", {.mayIo = true}, {}, 50),
        definition("File.write", {.mayIo = true}, {}, 60),
        definition("Bad.write", {.mayAllocate = true}, {}, 70)},
       {{"relay", "Logger.log", {}},
        {"sender", "Writer.write", {}}},
      {{"Console.log", "Logger.log", {}},
       {"File.write", "Writer.write", {}},
       {"Bad.write", "Writer.write", {}}}});

  const auto &logger = summary(result, "Logger.log").transitiveEffects;
  expect(logger.mayPanic && !logger.mayIo && !logger.mayAllocate,
         "unannotated interface method allows Panic only");
  const auto &writer = summary(result, "Writer.write").transitiveEffects;
  expect(writer.mayIo && writer.mayPanic && !writer.mayAllocate,
         "@May(IO) widens only the non-panic closed-world bound");
  expect(!hasDiagnostic(result, EffectDiagnosticCode::PureViolation, "relay") &&
             !hasDiagnostic(result, EffectDiagnosticCode::NoAllocViolation,
                            "sender"),
         "dyn calls must use the interface upper bound, not implementation bodies");
  expect(hasDiagnostic(result,
                       EffectDiagnosticCode::InterfaceEffectViolation,
                       "Console.log"),
         "implementation must not exceed the unannotated interface allowance");
  expect(!hasDiagnostic(result,
                        EffectDiagnosticCode::InterfaceEffectViolation,
                        "File.write"),
         "implementation within @May(IO) must be accepted");
  expect(hasDiagnostic(result,
                       EffectDiagnosticCode::InterfaceEffectViolation,
                       "Bad.write"),
         "implementation must not add effects outside @May(IO)");
}

void testMayTargetAndExternalPromises() {
  EffectFacts ioBound{.mayIo = true};
  EffectFacts panicBound{.mayPanic = true};
  EffectCheckInput input;
  input.functions = {
      definition("ordinary", {}, {}, 1),
      interfaceMethod("NoPanic.method", panicBound, {.noPanic = true}, 2),
      mayExternal("trusted_io", ioBound),
      definition("caller_noalloc", {}, {.noAlloc = true}, 10),
      definition("caller_pure", {}, {.pure = true}, 20),
      definition("caller_nopanic", {}, {.noPanic = true}, 30),
  };
  input.functions[0].mayBound = EffectFacts{};
  input.calls = {
      {"caller_noalloc", "trusted_io", {}},
      {"caller_pure", "trusted_io", {}},
      {"caller_nopanic", "trusted_io", {}},
  };
  const auto result = checkEffects(input);

  expect(hasDiagnostic(result, EffectDiagnosticCode::InvalidMayTarget,
                       "ordinary"),
         "@May on an ordinary function must be diagnosed as E0310");
  expect(hasDiagnostic(result, EffectDiagnosticCode::InvalidMayTarget,
                       "NoPanic.method"),
         "@May(Panic) must conflict with @NoPanic");
  expect(!hasDiagnostic(result, EffectDiagnosticCode::NoAllocViolation,
                        "caller_noalloc"),
         "external @May(IO) promise must satisfy @NoAlloc");
  expect(hasDiagnostic(result, EffectDiagnosticCode::PureViolation,
                       "caller_pure"),
         "@Pure must still reject promised IO effect");
  expect(!hasDiagnostic(result, EffectDiagnosticCode::NoPanicViolation,
                        "caller_nopanic"),
         "external @May() without Panic must satisfy @NoPanic");
}

void testTotalConstraint() {
  EffectCheckResult result = checkEffects(
      {{definition("recursive", {}, {.total = true}, 1),
        definition("plain", {}, {}, 2),
        definition("caller", {}, {.total = true}, 3)},
       {{"recursive", "recursive", {}}, {"caller", "plain", {}}}});
  expect(hasDiagnostic(result, EffectDiagnosticCode::TotalViolation,
                       "recursive") &&
             hasDiagnostic(result, EffectDiagnosticCode::TotalViolation,
                           "caller"),
         "@Total must reject recursion and non-total callees");

  result = checkEffects(
      {{definition("leaf", {}, {.total = true}, 1),
        definition("root", {}, {.total = true}, 2)},
       {{"root", "leaf", {}}}});
  expect(result.accepted(), "non-recursive @Total call chain should pass");
}

} // namespace

int main() {
  try {
    testDirectAndTransitiveCalls();
    testRecursiveSccPropagation();
    testUnknownAndProvenPureExternals();
    testStableDiagnosticsAndLexicalShortestPaths();
    testFullEffectKindsAndRequirements();
    testMayClosedWorldAndInterfaceImplementations();
    testMayTargetAndExternalPromises();
    testTotalConstraint();
    std::cout << "effect_check_test: PASS\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "effect_check_test: FAIL: " << error.what() << '\n';
    return 1;
  }
}
