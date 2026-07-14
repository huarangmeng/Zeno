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
          {"effect_check_test.zn", offset}};
}

EffectFunction external(std::string name, ExternalEffectSummary summary,
                        EffectFacts effects = {}) {
  return {std::move(name), EffectFunctionKind::External, effects, {}, summary,
          {"extern.h", 0}};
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

} // namespace

int main() {
  try {
    testDirectAndTransitiveCalls();
    testRecursiveSccPropagation();
    testUnknownAndProvenPureExternals();
    testStableDiagnosticsAndLexicalShortestPaths();
    std::cout << "effect_check_test: PASS\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "effect_check_test: FAIL: " << error.what() << '\n';
    return 1;
  }
}
