#pragma once

#include "hir.h"

#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zeno::stage0::semantic {

// Term language for the decidable fact system. Atoms are integer variables,
// `len(...)` calls, pure calls, and immutable old(...) snapshots. Affine terms
// carry a constant offset so `index + 2 <= len(data)` normalizes to the
// difference constraint `index - len(data) <= -2`.
enum class FactTermKind : std::uint8_t {
  Constant,
  Variable,
  LengthOf,
  PureCall,
  Affine,
  Old,
};

struct FactTerm {
  FactTermKind kind = FactTermKind::Constant;
  std::int64_t constant = 0;
  std::string name;
  std::vector<FactTerm> operands;
  std::int64_t offset = 0;

};

[[nodiscard]] FactTerm factConstant(std::int64_t value);
[[nodiscard]] FactTerm factVariable(std::string name);
[[nodiscard]] FactTerm factLen(FactTerm receiver);
[[nodiscard]] FactTerm factPureCall(std::string name,
                                     std::vector<FactTerm> arguments);
[[nodiscard]] FactTerm factAddConstant(FactTerm term, std::int64_t delta);
[[nodiscard]] FactTerm factOld(FactTerm term);
[[nodiscard]] std::string factTermKey(const FactTerm &term);

enum class FactComparison : std::uint8_t {
  Equal,
  NotEqual,
  Less,
  LessEqual,
  Greater,
  GreaterEqual,
};

struct FactCondition {
  FactTerm lhs;
  FactComparison comparison = FactComparison::Equal;
  FactTerm rhs;

};

// lhs - rhs <= bound
struct DifferenceConstraint {
  FactTerm lhs;
  FactTerm rhs;
  std::int64_t bound = 0;

};

struct FactPredicate {
  std::string name;
  std::vector<FactTerm> arguments;

};

enum class FactTruth : std::uint8_t { False, Unknown, True };

struct FactBounds {
  std::optional<std::int64_t> lower;
  std::optional<std::int64_t> upper;

  auto operator<=>(const FactBounds &) const = default;
};

enum class FactArithmeticOp : std::uint8_t { Add, Subtract, Multiply };

// Deterministic difference-constraint solver over integers. Constraints are
// normalized to x - y <= c (plus constant bounds through a zero node and
// negative-cycle detection). Complete for difference logic; it also keeps a
// predicate congruence table so equal terms share predicate truth, which makes
// MapSlot hasSlot(slot) facts follow slot equality.
class FactSolver {
public:
  FactSolver() = default;

  // Returns true when the resulting fact set is satisfiable.
  bool addDifference(const FactTerm &lhs, const FactTerm &rhs,
                     std::int64_t bound);
  bool addCondition(const FactCondition &condition, bool truth = true);
  bool addEqual(const FactTerm &lhs, const FactTerm &rhs);
  bool addDisequality(const FactTerm &lhs, const FactTerm &rhs);
  bool addPredicate(const FactPredicate &predicate, bool value = true);
  // for i in lower..upper (exclusive) or lower..=upper (inclusive).
  bool addLoopRange(const FactTerm &index, const FactTerm &lower,
                    const FactTerm &upper, bool inclusive = false);

  [[nodiscard]] bool satisfiable() const;
  [[nodiscard]] bool entailsDifference(const FactTerm &lhs,
                                       const FactTerm &rhs,
                                       std::int64_t bound) const;
  [[nodiscard]] bool entailsCondition(const FactCondition &condition) const;
  [[nodiscard]] bool provesEqual(const FactTerm &lhs,
                                 const FactTerm &rhs) const;
  [[nodiscard]] bool provesNotEqual(const FactTerm &lhs,
                                    const FactTerm &rhs) const;
  [[nodiscard]] FactTruth predicateTruth(const FactPredicate &predicate) const;
  [[nodiscard]] FactBounds bounds(const FactTerm &term) const;
  [[nodiscard]] bool proveRange(const FactTerm &term, std::int64_t minimum,
                                std::int64_t maximum) const;
  [[nodiscard]] bool proveNoOverflow(const FactTerm &lhs, FactArithmeticOp op,
                                     const FactTerm &rhs,
                                     std::int64_t minimumResult,
                                     std::int64_t maximumResult) const;

  // Invalidation: facts mentioning paths under `locationPath` (including
  // len(path) and hasSlot facts) are removed. Pre-state facts are preserved
  // under old(...) snapshots so @Ensures clauses such as
  // `len == old(len)` can relink them. Returns true if anything changed.
  bool invalidateLocation(std::string_view locationPath);
  bool mutateLocation(std::string_view locationPath,
                      const std::vector<FactCondition> &ensures = {},
                      const std::vector<FactPredicate> &ensuresPredicates = {});

  [[nodiscard]] const std::vector<DifferenceConstraint> &
  constraints() const {
    return constraints_;
  }

private:
  struct KnownPredicate {
    FactPredicate predicate;
    bool value = true;
  };
  struct KnownDisequality {
    FactTerm lhs;
    FactTerm rhs;
  };
  struct Normalized {
    std::string lhs;
    std::string rhs;
    std::int64_t bound = 0;
  };

  struct NormalizedTerm {
    std::string atom;
    std::int64_t offset = 0;
  };

  [[nodiscard]] static NormalizedTerm normalize(const FactTerm &term);
  void invalidateCache() const { dirty_ = true; }
  void ensureComputed() const;
  [[nodiscard]] bool hasPredicateConflict() const;
  [[nodiscard]] bool hasDisequalityConflict() const;

  std::vector<DifferenceConstraint> constraints_;
  std::vector<KnownPredicate> predicates_;
  std::vector<KnownDisequality> disequalities_;

  mutable bool dirty_ = true;
  mutable bool inconsistent_ = false;
  mutable std::vector<std::string> nodes_;
  mutable std::vector<Normalized> normalized_;
  mutable std::vector<std::vector<std::int64_t>> distances_;
};

enum class FactDiagnosticCode : std::uint8_t {
  ContradictoryRequires,
  UnprovenEnsure,
  UnprovenNoPanic,
  UnprovenBounds,
};

struct FactProofObligation {
  FactCondition condition;
  SourceSpan span;
  std::string description;

};

struct FactOverflowObligation {
  FactTerm lhs;
  FactArithmeticOp op = FactArithmeticOp::Add;
  FactTerm rhs;
  std::int64_t minimumResult = 0;
  std::int64_t maximumResult = 0;
  SourceSpan span;
  std::string description;

};

struct FactFunctionInput {
  std::string name;
  SourceSpan span;
  std::vector<FactCondition> preconditions;
  std::vector<FactPredicate> preconditionsPredicates;
  std::vector<FactCondition> ensures;
  std::vector<FactPredicate> ensuresPredicates;
  bool noPanic = false;
  std::vector<FactProofObligation> obligations;
  std::vector<FactOverflowObligation> overflows;

};

struct FactDiagnostic {
  FactDiagnosticCode code = FactDiagnosticCode::UnprovenEnsure;
  std::string function;
  SourceSpan span;
  std::string message;

  auto operator<=>(const FactDiagnostic &) const = default;
};

struct FactCheckResult {
  FactSolver facts;
  std::vector<FactDiagnostic> diagnostics;

  [[nodiscard]] bool accepted() const { return diagnostics.empty(); }
};

// Verifies a function's `@Requires` assumptions against its `@Ensures`
// promises and (under `@NoPanic`) its static proof obligations.
[[nodiscard]] FactCheckResult checkFactFunction(const FactFunctionInput &input);

// Call-site checks: the caller's current facts must entail each callee
// precondition; applying a call invalidates the mutated location and then
// asserts the callee's postconditions.
[[nodiscard]] bool
proveCallPreconditions(const FactSolver &callerFacts,
                       const FactFunctionInput &callee,
                       std::vector<FactCondition> *missing = nullptr);
void applyCallPostconditions(FactSolver &callerFacts,
                             const FactFunctionInput &callee,
                             std::string_view mutatedLocation = {});

} // namespace zeno::stage0::semantic
