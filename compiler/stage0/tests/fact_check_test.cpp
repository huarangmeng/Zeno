#include "../src/fact_check.h"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace zeno::stage0;
using namespace zeno::stage0::semantic;

class TestFailure : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

void expect(bool condition, std::string_view message) {
  if (!condition)
    throw TestFailure(std::string(message));
}

SourceSpan span(std::string file = "FactCheckTest.zn",
                std::uint32_t offset = 0) {
  return {std::move(file), {offset, 1, offset + 1},
          {offset + 1, 1, offset + 2}};
}

FactTerm variable(std::string name) { return factVariable(std::move(name)); }

FactCondition condition(FactTerm lhs, FactComparison comparison, FactTerm rhs) {
  return {std::move(lhs), comparison, std::move(rhs)};
}

FactPredicate hasSlot(std::string map, std::string slot) {
  return {"hasSlot", {variable(std::move(map)), variable(std::move(slot))}};
}

bool hasFactDiagnostic(const FactCheckResult &result,
                       FactDiagnosticCode code) {
  return std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
                     [&](const auto &diagnostic) {
                       return diagnostic.code == code;
                     });
}

void testDifferenceConstraintsAndBounds() {
  FactSolver solver;
  const auto index = variable("index");
  const auto data = variable("data");
  const auto dataLen = factLen(data);
  // index + 2 <= len(data)  =>  index - len <= -2
  expect(solver.addCondition(
             condition(factAddConstant(index, 2), FactComparison::LessEqual,
                       dataLen)),
         "index + 2 <= len(data) should be satisfiable");
  expect(solver.entailsCondition(
             condition(index, FactComparison::Less, dataLen)),
         "linear offset normalization must prove index < len(data)");
  expect(solver.entailsCondition(
             condition(factAddConstant(index, 1), FactComparison::LessEqual,
                       dataLen)),
         "entailed affine bound should respect constants");

  FactSolver chain;
  const auto a = variable("a");
  const auto b = variable("b");
  const auto c = variable("c");
  chain.addDifference(a, b, 3);
  chain.addDifference(b, c, 2);
  expect(chain.entailsDifference(a, c, 5),
         "shortest paths must compose difference constraints");
  expect(!chain.entailsDifference(a, c, 4),
         "difference logic must stay complete and not over-prove");

  FactSolver bounded;
  const auto x = variable("x");
  bounded.addDifference(x, factConstant(10), 0);  // x <= 10
  bounded.addDifference(factConstant(0), x, 0);   // x >= 0
  const auto range = bounded.bounds(x);
  expect(range.lower && *range.lower == 0 && range.upper &&
             *range.upper == 10,
         "constant bounds through the zero node must be exact");
  expect(bounded.proveRange(x, 0, 10) &&
             !bounded.proveRange(x, 0, 9),
         "range proof follows computed inline bounds");

  FactSolver unsat;
  unsat.addDifference(x, factConstant(0), 0);
  unsat.addDifference(factConstant(1), x, 0);
  expect(!unsat.satisfiable(),
         "negative cycle must mark the system unsatisfiable");

  const auto key = factTermKey(factAddConstant(variable("i"), 2));
  expect(key == factTermKey(factAddConstant(variable("i"), 2)) &&
             key != factTermKey(factAddConstant(variable("i"), 3)),
         "term keys must be deterministic and offset sensitive");
}

void testConditionRefinementAndLoops() {
  FactSolver comparisons;
  const auto x = variable("x");
  const auto y = variable("y");
  comparisons.addCondition(
      condition(x, FactComparison::Less, y), true);
  expect(comparisons.entailsCondition(
             condition(x, FactComparison::Less, y)),
         "true branch refines <");
  FactSolver falseBranch;
  falseBranch.addCondition(
      condition(x, FactComparison::Less, y), false);
  expect(falseBranch.entailsCondition(
             condition(y, FactComparison::LessEqual, x)),
         "false branch of < yields >= (x >= y)");

  FactSolver unequal;
  unequal.addCondition(
      condition(x, FactComparison::NotEqual, y), true);
  expect(unequal.provesNotEqual(x, y),
         "not-equal branch fact must be retained");
  expect(unequal.satisfiable(), "x != y is satisfiable");
  unequal.addEqual(x, y);
  expect(!unequal.satisfiable(),
         "equality must contradict an existing disequality");

  FactSolver exclusiveLoop;
  const auto i = variable("i");
  const auto len = factLen(variable("data"));
  expect(exclusiveLoop.addLoopRange(i, factConstant(0), len, false),
         "exclusive loop range should be satisfiable");
  expect(exclusiveLoop.entailsCondition(
             condition(i, FactComparison::GreaterEqual, factConstant(0))) &&
             exclusiveLoop.entailsCondition(
                 condition(i, FactComparison::Less, len)),
         "for i in 0..len gives 0 <= i < len");
  expect(!exclusiveLoop.entailsCondition(
             condition(i, FactComparison::GreaterEqual, len)),
         "exclusive loop rules out i >= len");

  FactSolver inclusiveLoop;
  expect(inclusiveLoop.addLoopRange(i, factConstant(0), len, true),
         "inclusive loop range should be satisfiable");
  expect(inclusiveLoop.entailsCondition(
             condition(i, FactComparison::LessEqual, len)) &&
             !inclusiveLoop.entailsCondition(
                 condition(i, FactComparison::Less, len)),
         "inclusive range gives i <= len but not i < len");
}

void testMapSlotCongruenceAndInvalidation() {
  FactSolver solver;
  const auto map = variable("map");
  const auto slot = variable("slot");
  const auto otherSlot = variable("otherSlot");
  expect(solver.addPredicate(hasSlot("map", "slot"), true),
         "hasSlot fact should be satisfiable");
  expect(solver.predicateTruth(hasSlot("map", "slot")) == FactTruth::True,
         "recorded predicate is known true");
  expect(solver.predicateTruth(hasSlot("map", "otherSlot")) ==
             FactTruth::Unknown,
         "unrelated slot predicate is unknown before equality");
  solver.addEqual(slot, otherSlot);
  expect(solver.predicateTruth(hasSlot("map", "otherSlot")) ==
             FactTruth::True,
         "predicate congruence follows slot equality");
  solver.addPredicate(hasSlot("map", "otherSlot"), false);
  expect(!solver.satisfiable(),
         "contradictory congruent hasSlot facts must be unsatisfiable");

  FactSolver mapFacts;
  const auto len = factLen(variable("map"));
  mapFacts.addDifference(len, factConstant(10), 0);
  mapFacts.addPredicate(hasSlot("map", "slot"), true);
  const auto oldLen = factOld(len);
  const std::vector<FactCondition> atMutEnsures = {
      condition(len, FactComparison::Equal, oldLen)};
  const std::vector<FactPredicate> atMutPredicates = {hasSlot("map", "slot")};
  expect(mapFacts.mutateLocation("map", atMutEnsures, atMutPredicates),
         "atMut ensures preserve hasSlot and len invariants");
  expect(mapFacts.predicateTruth(hasSlot("map", "slot")) == FactTruth::True,
         "atMut @Ensures restores hasSlot after invalidation");
  const auto range = mapFacts.bounds(len);
  expect(range.upper && *range.upper == 10,
         "len == old(len) must retain the pre-state upper bound");
  expect(mapFacts.satisfiable(), "mutated map facts remain satisfiable");

  FactSolver structural;
  structural.addPredicate(hasSlot("map", "slot"), true);
  structural.addDifference(factLen(variable("map")), factConstant(10), 0);
  expect(structural.invalidateLocation("map"),
         "structural mutation invalidates facts mentioning the map");
  expect(structural.predicateTruth(hasSlot("map", "slot")) ==
             FactTruth::Unknown,
         "structural mutation drops current hasSlot facts");
  const auto lost = structural.bounds(factLen(variable("map")));
  expect(!lost.upper,
         "structural mutation without old(len) ensure drops len bounds");
}

void testNoPanicProofAndContracts() {
  const auto a = variable("a");
  const auto b = variable("b");
  FactFunctionInput safe;
  safe.name = "safeAdd";
  safe.span = span();
  safe.noPanic = true;
  safe.preconditions = {
      condition(a, FactComparison::LessEqual, factConstant(100)),
      condition(a, FactComparison::GreaterEqual, factConstant(0)),
      condition(b, FactComparison::LessEqual, factConstant(100)),
      condition(b, FactComparison::GreaterEqual, factConstant(0)),
  };
  safe.overflows = {{a, FactArithmeticOp::Add, b, 0, 4294967295, span(), ""}};
  const auto safeResult = checkFactFunction(safe);
  expect(safeResult.accepted(),
         "bounded operands must prove unsigned addition cannot overflow");

  FactFunctionInput unsafe = safe;
  unsafe.name = "unsafeAdd";
  unsafe.preconditions.clear();
  const auto unsafeResult = checkFactFunction(unsafe);
  expect(hasFactDiagnostic(unsafeResult,
                           FactDiagnosticCode::UnprovenNoPanic),
         "unknown operand ranges must reject @NoPanic overflow proof");

  FactFunctionInput contract;
  contract.name = "bounded";
  contract.span = span();
  contract.preconditions = {condition(variable("x"), FactComparison::Less,
                                variable("y"))};
  contract.ensures = {condition(variable("x"), FactComparison::Less,
                               variable("y"))};
  expect(checkFactFunction(contract).accepted(),
         "@Requires assumption should entail an equivalent @Ensures");

  FactFunctionInput unproven = contract;
  unproven.name = "unproven";
  unproven.ensures = {condition(variable("x"), FactComparison::GreaterEqual,
                                variable("y"))};
  expect(hasFactDiagnostic(checkFactFunction(unproven),
                           FactDiagnosticCode::UnprovenEnsure),
         "unentailed @Ensures must be rejected");

  FactFunctionInput contradictory;
  contradictory.name = "contradictory";
  contradictory.span = span();
  contradictory.preconditions = {
      condition(variable("x"), FactComparison::Less, factConstant(0)),
      condition(variable("x"), FactComparison::Greater, factConstant(0))};
  expect(hasFactDiagnostic(checkFactFunction(contradictory),
                           FactDiagnosticCode::ContradictoryRequires),
         "contradictory @Requires assumptions must be diagnosed");

  FactFunctionInput callee;
  callee.name = "at";
  callee.preconditions = {condition(variable("index"), FactComparison::Less,
                               factLen(variable("data")))};
  FactSolver caller;
  caller.addCondition(condition(factAddConstant(variable("index"), 2),
                               FactComparison::LessEqual,
                               factLen(variable("data"))));
  expect(proveCallPreconditions(caller, callee),
         "caller facts must prove callee @Requires via offset arithmetic");
  FactSolver weakCaller;
  std::vector<FactCondition> missing;
  expect(!proveCallPreconditions(weakCaller, callee, &missing) &&
             missing.size() == 1,
         "missing preconditions must be reported at call sites");

  FactFunctionInput slotContract;
  slotContract.name = "atMut";
  slotContract.ensures = {
      condition(factLen(variable("map")), FactComparison::Equal,
                factOld(factLen(variable("map"))))};
  slotContract.ensuresPredicates = {hasSlot("map", "slot")};
  caller.addPredicate(hasSlot("map", "slot"), true);
  caller.addDifference(factLen(variable("map")), factConstant(8), 0);
  applyCallPostconditions(caller, slotContract, "map");
  expect(caller.predicateTruth(hasSlot("map", "slot")) == FactTruth::True,
         "call postconditions restore hasSlot after mutation invalidation");
  const auto lenRange = caller.bounds(factLen(variable("map")));
  expect(lenRange.upper && *lenRange.upper == 8,
         "call @Ensures len == old(len) keeps the old bound");
}

void testDeterministicResults() {
  auto build = [](bool reversed) {
    FactSolver solver;
    const auto x = variable("x");
    const auto y = variable("y");
    if (reversed) {
      solver.addDifference(x, y, 3);
      solver.addDifference(y, factConstant(5), 0);
      solver.addPredicate(hasSlot("map", "slot"), true);
    } else {
      solver.addPredicate(hasSlot("map", "slot"), true);
      solver.addDifference(y, factConstant(5), 0);
      solver.addDifference(x, y, 3);
    }
    return solver;
  };
  const auto first = build(false);
  const auto second = build(true);
  expect(first.satisfiable() == second.satisfiable() &&
             first.entailsCondition(condition(variable("x"),
                                              FactComparison::LessEqual,
                                              factConstant(8))) ==
                 second.entailsCondition(condition(
                     variable("x"), FactComparison::LessEqual,
                     factConstant(8))) &&
             first.predicateTruth(hasSlot("map", "slot")) ==
                 second.predicateTruth(hasSlot("map", "slot")),
         "constraint insertion order must not affect solver conclusions");
}

} // namespace

int main() {
  try {
    testDifferenceConstraintsAndBounds();
    testConditionRefinementAndLoops();
    testMapSlotCongruenceAndInvalidation();
    testNoPanicProofAndContracts();
    testDeterministicResults();
  } catch (const std::exception &error) {
    std::cerr << "fact_check_test: FAIL: " << error.what() << '\n';
    return 1;
  }
  std::cout << "fact_check_test: PASS\n";
  return 0;
}
