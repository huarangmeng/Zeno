#include "fact_check.h"

#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <tuple>
#include <utility>

namespace zeno::stage0::semantic {
namespace {

constexpr const char *kZeroAtom = "#0";
constexpr std::int64_t kInfinity = 4'000'000'000'000'000'000LL;

std::string lengthPrefixed(std::string_view value) {
  return std::to_string(value.size()) + ":" + std::string(value);
}

std::int64_t clampToInt64(__int128 value) {
  if (value > std::numeric_limits<std::int64_t>::max())
    return std::numeric_limits<std::int64_t>::max();
  if (value < std::numeric_limits<std::int64_t>::min())
    return std::numeric_limits<std::int64_t>::min();
  return static_cast<std::int64_t>(value);
}

bool pathMatches(std::string_view name, std::string_view location) {
  if (name == location)
    return true;
  const auto child = [](std::string_view full, std::string_view prefix) {
    return full.size() > prefix.size() &&
           full.compare(0, prefix.size(), prefix) == 0 &&
           full[prefix.size()] == '.';
  };
  return child(name, location) || child(location, name);
}

bool termMentionsLocation(const FactTerm &term, std::string_view location) {
  switch (term.kind) {
  case FactTermKind::Constant:
    return false;
  case FactTermKind::Old:
    // old(...) snapshots describe the pre-mutation state and are immutable.
    return false;
  case FactTermKind::Variable:
    return pathMatches(term.name, location);
  case FactTermKind::Affine:
    return !term.operands.empty() &&
           termMentionsLocation(term.operands.front(), location);
  case FactTermKind::LengthOf:
    return !term.operands.empty() &&
           termMentionsLocation(term.operands.front(), location);
  case FactTermKind::PureCall:
    for (const auto &operand : term.operands)
      if (termMentionsLocation(operand, location))
        return true;
    return false;
  }
  return false;
}

FactCondition negateCondition(FactCondition condition) {
  switch (condition.comparison) {
  case FactComparison::Equal:
    condition.comparison = FactComparison::NotEqual;
    break;
  case FactComparison::NotEqual:
    condition.comparison = FactComparison::Equal;
    break;
  case FactComparison::Less:
    condition.comparison = FactComparison::GreaterEqual;
    break;
  case FactComparison::LessEqual:
    condition.comparison = FactComparison::Greater;
    break;
  case FactComparison::Greater:
    condition.comparison = FactComparison::LessEqual;
    break;
  case FactComparison::GreaterEqual:
    condition.comparison = FactComparison::Less;
    break;
  }
  return condition;
}

} // namespace

FactTerm factConstant(std::int64_t value) {
  FactTerm term;
  term.kind = FactTermKind::Constant;
  term.constant = value;
  return term;
}

FactTerm factVariable(std::string name) {
  FactTerm term;
  term.kind = FactTermKind::Variable;
  term.name = std::move(name);
  return term;
}

FactTerm factLen(FactTerm receiver) {
  FactTerm term;
  term.kind = FactTermKind::LengthOf;
  term.operands.push_back(std::move(receiver));
  return term;
}

FactTerm factPureCall(std::string name, std::vector<FactTerm> arguments) {
  FactTerm term;
  term.kind = FactTermKind::PureCall;
  term.name = std::move(name);
  term.operands = std::move(arguments);
  return term;
}

FactTerm factAddConstant(FactTerm term, std::int64_t delta) {
  if (term.kind == FactTermKind::Constant) {
    term.constant = clampToInt64(static_cast<__int128>(term.constant) + delta);
    return term;
  }
  if (term.kind == FactTermKind::Affine) {
    term.offset = clampToInt64(static_cast<__int128>(term.offset) + delta);
    return term;
  }
  FactTerm affine;
  affine.kind = FactTermKind::Affine;
  affine.offset = delta;
  affine.operands.push_back(std::move(term));
  return affine;
}

FactTerm factOld(FactTerm term) {
  if (term.kind == FactTermKind::Old)
    return term;
  FactTerm old;
  old.kind = FactTermKind::Old;
  old.operands.push_back(std::move(term));
  return old;
}

std::string factTermKey(const FactTerm &term) {
  switch (term.kind) {
  case FactTermKind::Constant:
    return "c:" + std::to_string(term.constant);
  case FactTermKind::Variable:
    return "v:" + lengthPrefixed(term.name);
  case FactTermKind::LengthOf:
    return "len(" + (term.operands.empty() ? std::string()
                                           : factTermKey(term.operands.front())) +
           ")";
  case FactTermKind::PureCall: {
    std::string key = "call:" + lengthPrefixed(term.name) + "(";
    for (std::size_t index = 0; index < term.operands.size(); ++index) {
      if (index != 0)
        key += ',';
      key += factTermKey(term.operands[index]);
    }
    key += ')';
    return key;
  }
  case FactTermKind::Affine:
    return "affine(" +
           (term.operands.empty() ? std::string()
                                  : factTermKey(term.operands.front())) +
           "," + std::to_string(term.offset) + ")";
  case FactTermKind::Old:
    return "old(" +
           (term.operands.empty() ? std::string()
                                  : factTermKey(term.operands.front())) +
           ")";
  }
  return "?";
}

FactSolver::NormalizedTerm FactSolver::normalize(const FactTerm &term) {
  if (term.kind == FactTermKind::Constant)
    return {kZeroAtom, term.constant};
  if (term.kind == FactTermKind::Affine) {
    if (term.operands.empty())
      return {kZeroAtom, term.offset};
    auto inner = normalize(term.operands.front());
    inner.offset =
        clampToInt64(static_cast<__int128>(inner.offset) + term.offset);
    return inner;
  }
  return {factTermKey(term), 0};
}

void FactSolver::ensureComputed() const {
  if (!dirty_)
    return;
  dirty_ = false;
  normalized_.clear();
  nodes_.clear();
  nodes_.push_back(kZeroAtom);
  std::set<std::string> others;
  for (const auto &constraint : constraints_) {
    const auto lhs = normalize(constraint.lhs);
    const auto rhs = normalize(constraint.rhs);
    Normalized entry;
    entry.lhs = lhs.atom;
    entry.rhs = rhs.atom;
    entry.bound = clampToInt64(
        static_cast<__int128>(constraint.bound) - lhs.offset + rhs.offset);
    normalized_.push_back(std::move(entry));
    if (lhs.atom != kZeroAtom)
      others.insert(lhs.atom);
    if (rhs.atom != kZeroAtom)
      others.insert(rhs.atom);
  }
  nodes_.insert(nodes_.end(), others.begin(), others.end());
  std::map<std::string, std::size_t> index;
  for (std::size_t i = 0; i < nodes_.size(); ++i)
    index.emplace(nodes_[i], i);
  const std::size_t count = nodes_.size();
  distances_.assign(count, std::vector<std::int64_t>(count, kInfinity));
  for (std::size_t i = 0; i < count; ++i)
    distances_[i][i] = 0;
  for (const auto &entry : normalized_) {
    const auto from = index.find(entry.rhs);
    const auto to = index.find(entry.lhs);
    if (from == index.end() || to == index.end())
      continue;
    auto &cell = distances_[from->second][to->second];
    cell = std::min(cell, entry.bound);
  }
  constexpr std::int64_t kLimit = kInfinity / 2;
  for (std::size_t k = 0; k < count; ++k) {
    for (std::size_t i = 0; i < count; ++i) {
      if (distances_[i][k] >= kInfinity)
        continue;
      for (std::size_t j = 0; j < count; ++j) {
        if (distances_[k][j] >= kInfinity)
          continue;
        const __int128 candidate =
            static_cast<__int128>(distances_[i][k]) + distances_[k][j];
        const std::int64_t clamped =
            candidate > kLimit
                ? kLimit
                : (candidate < -kLimit ? -kLimit
                                       : static_cast<std::int64_t>(candidate));
        if (clamped < distances_[i][j])
          distances_[i][j] = clamped;
      }
    }
  }
  inconsistent_ = false;
  for (std::size_t i = 0; i < count; ++i)
    if (distances_[i][i] < 0) {
      inconsistent_ = true;
      break;
    }
}

bool FactSolver::hasPredicateConflict() const {
  for (std::size_t i = 0; i < predicates_.size(); ++i) {
    for (std::size_t j = i + 1; j < predicates_.size(); ++j) {
      const auto &left = predicates_[i];
      const auto &right = predicates_[j];
      if (left.value == right.value ||
          left.predicate.name != right.predicate.name ||
          left.predicate.arguments.size() != right.predicate.arguments.size())
        continue;
      bool same = true;
      for (std::size_t arg = 0; arg < left.predicate.arguments.size(); ++arg) {
        if (!provesEqual(left.predicate.arguments[arg],
                         right.predicate.arguments[arg])) {
          same = false;
          break;
        }
      }
      if (same)
        return true;
    }
  }
  return false;
}

bool FactSolver::hasDisequalityConflict() const {
  for (const auto &entry : disequalities_) {
    if (provesEqual(entry.lhs, entry.rhs))
      return true;
  }
  return false;
}

bool FactSolver::satisfiable() const {
  ensureComputed();
  if (inconsistent_)
    return false;
  if (hasPredicateConflict())
    return false;
  if (hasDisequalityConflict())
    return false;
  return true;
}

bool FactSolver::addDifference(const FactTerm &lhs, const FactTerm &rhs,
                               std::int64_t bound) {
  constraints_.push_back({lhs, rhs, bound});
  invalidateCache();
  return satisfiable();
}

bool FactSolver::addEqual(const FactTerm &lhs, const FactTerm &rhs) {
  const bool first = addDifference(lhs, rhs, 0);
  const bool second = addDifference(rhs, lhs, 0);
  return first && second;
}

bool FactSolver::addDisequality(const FactTerm &lhs, const FactTerm &rhs) {
  disequalities_.push_back({lhs, rhs});
  invalidateCache();
  return satisfiable();
}

bool FactSolver::addPredicate(const FactPredicate &predicate, bool value) {
  predicates_.push_back({predicate, value});
  invalidateCache();
  return satisfiable();
}

bool FactSolver::addCondition(const FactCondition &condition, bool truth) {
  FactCondition effective = condition;
  if (!truth)
    effective = negateCondition(effective);
  switch (effective.comparison) {
  case FactComparison::Equal:
    return addEqual(effective.lhs, effective.rhs);
  case FactComparison::NotEqual:
    return addDisequality(effective.lhs, effective.rhs);
  case FactComparison::Less:
    return addDifference(effective.lhs, effective.rhs, -1);
  case FactComparison::LessEqual:
    return addDifference(effective.lhs, effective.rhs, 0);
  case FactComparison::Greater:
    return addDifference(effective.rhs, effective.lhs, -1);
  case FactComparison::GreaterEqual:
    return addDifference(effective.rhs, effective.lhs, 0);
  }
  return false;
}

bool FactSolver::addLoopRange(const FactTerm &index, const FactTerm &lower,
                              const FactTerm &upper, bool inclusive) {
  const bool lowerOk = addCondition(
      {index, FactComparison::GreaterEqual, lower}, true);
  const bool upperOk = addCondition(
      {index, inclusive ? FactComparison::LessEqual : FactComparison::Less,
       upper},
      true);
  return lowerOk && upperOk;
}

bool FactSolver::entailsDifference(const FactTerm &lhs, const FactTerm &rhs,
                                   std::int64_t bound) const {
  ensureComputed();
  if (inconsistent_)
    return true;
  const auto left = normalize(lhs);
  const auto right = normalize(rhs);
  const __int128 limit = static_cast<__int128>(bound) - left.offset +
                         right.offset;
  if (left.atom == right.atom)
    return limit >= 0;
  const auto leftIndex =
      std::find(nodes_.begin(), nodes_.end(), left.atom);
  const auto rightIndex =
      std::find(nodes_.begin(), nodes_.end(), right.atom);
  if (leftIndex == nodes_.end() || rightIndex == nodes_.end())
    return false;
  const auto distance =
      distances_[static_cast<std::size_t>(rightIndex - nodes_.begin())]
                [static_cast<std::size_t>(leftIndex - nodes_.begin())];
  if (distance >= kInfinity)
    return false;
  return static_cast<__int128>(distance) <= limit;
}

bool FactSolver::entailsCondition(const FactCondition &condition) const {
  switch (condition.comparison) {
  case FactComparison::Equal:
    return provesEqual(condition.lhs, condition.rhs);
  case FactComparison::NotEqual:
    return provesNotEqual(condition.lhs, condition.rhs);
  case FactComparison::Less:
    return entailsDifference(condition.lhs, condition.rhs, -1);
  case FactComparison::LessEqual:
    return entailsDifference(condition.lhs, condition.rhs, 0);
  case FactComparison::Greater:
    return entailsDifference(condition.rhs, condition.lhs, -1);
  case FactComparison::GreaterEqual:
    return entailsDifference(condition.rhs, condition.lhs, 0);
  }
  return false;
}

bool FactSolver::provesEqual(const FactTerm &lhs,
                             const FactTerm &rhs) const {
  return entailsDifference(lhs, rhs, 0) &&
         entailsDifference(rhs, lhs, 0);
}

bool FactSolver::provesNotEqual(const FactTerm &lhs,
                                const FactTerm &rhs) const {
  if (provesEqual(lhs, rhs))
    return false;
  if (entailsDifference(lhs, rhs, -1) ||
      entailsDifference(rhs, lhs, -1))
    return true;
  for (const auto &entry : disequalities_) {
    if ((provesEqual(lhs, entry.lhs) && provesEqual(rhs, entry.rhs)) ||
        (provesEqual(lhs, entry.rhs) && provesEqual(rhs, entry.lhs)))
      return true;
  }
  return false;
}

FactTruth FactSolver::predicateTruth(const FactPredicate &predicate) const {
  ensureComputed();
  bool sawTrue = false;
  bool sawFalse = false;
  for (const auto &known : predicates_) {
    if (known.predicate.name != predicate.name ||
        known.predicate.arguments.size() != predicate.arguments.size())
      continue;
    bool congruent = true;
    for (std::size_t index = 0; index < predicate.arguments.size(); ++index) {
      if (!provesEqual(known.predicate.arguments[index],
                       predicate.arguments[index])) {
        congruent = false;
        break;
      }
    }
    if (!congruent)
      continue;
    if (known.value)
      sawTrue = true;
    else
      sawFalse = true;
  }
  if (sawTrue && sawFalse)
    return FactTruth::Unknown;
  if (sawTrue)
    return FactTruth::True;
  if (sawFalse)
    return FactTruth::False;
  return FactTruth::Unknown;
}

FactBounds FactSolver::bounds(const FactTerm &term) const {
  ensureComputed();
  FactBounds result;
  const auto normalized = normalize(term);
  if (normalized.atom == kZeroAtom) {
    result.lower = normalized.offset;
    result.upper = normalized.offset;
    return result;
  }
  const auto found = std::find(nodes_.begin(), nodes_.end(), normalized.atom);
  if (found == nodes_.end())
    return result;
  const auto index = static_cast<std::size_t>(found - nodes_.begin());
  if (distances_[0][index] < kInfinity) {
    result.upper = clampToInt64(
        static_cast<__int128>(distances_[0][index]) + normalized.offset);
  }
  if (distances_[index][0] < kInfinity) {
    result.lower = clampToInt64(
        -static_cast<__int128>(distances_[index][0]) + normalized.offset);
  }
  return result;
}

bool FactSolver::proveRange(const FactTerm &term, std::int64_t minimum,
                            std::int64_t maximum) const {
  const auto range = bounds(term);
  return range.lower && range.upper && *range.lower >= minimum &&
         *range.upper <= maximum;
}

bool FactSolver::proveNoOverflow(const FactTerm &lhs, FactArithmeticOp op,
                                 const FactTerm &rhs,
                                 std::int64_t minimumResult,
                                 std::int64_t maximumResult) const {
  const auto left = bounds(lhs);
  const auto right = bounds(rhs);
  if (!left.lower || !left.upper || !right.lower || !right.upper)
    return false;
  const __int128 ll = *left.lower;
  const __int128 lh = *left.upper;
  const __int128 rl = *right.lower;
  const __int128 rh = *right.upper;
  __int128 low = 0;
  __int128 high = 0;
  switch (op) {
  case FactArithmeticOp::Add:
    low = ll + rl;
    high = lh + rh;
    break;
  case FactArithmeticOp::Subtract:
    low = ll - rh;
    high = lh - rl;
    break;
  case FactArithmeticOp::Multiply: {
    const __int128 products[4] = {ll * rl, ll * rh, lh * rl, lh * rh};
    low = products[0];
    high = products[0];
    for (std::size_t index = 1; index < 4; ++index) {
      low = std::min(low, products[index]);
      high = std::max(high, products[index]);
    }
    break;
  }
  }
  return low >= minimumResult && high <= maximumResult;
}

bool FactSolver::invalidateLocation(std::string_view locationPath) {
  bool changed = false;
  for (auto &constraint : constraints_) {
    if (termMentionsLocation(constraint.lhs, locationPath)) {
      constraint.lhs = factOld(std::move(constraint.lhs));
      changed = true;
    }
    if (termMentionsLocation(constraint.rhs, locationPath)) {
      constraint.rhs = factOld(std::move(constraint.rhs));
      changed = true;
    }
  }
  for (auto &known : predicates_) {
    for (auto &argument : known.predicate.arguments) {
      if (termMentionsLocation(argument, locationPath)) {
        argument = factOld(std::move(argument));
        changed = true;
      }
    }
  }
  for (auto &entry : disequalities_) {
    if (termMentionsLocation(entry.lhs, locationPath)) {
      entry.lhs = factOld(std::move(entry.lhs));
      changed = true;
    }
    if (termMentionsLocation(entry.rhs, locationPath)) {
      entry.rhs = factOld(std::move(entry.rhs));
      changed = true;
    }
  }
  if (changed)
    invalidateCache();
  return changed;
}

bool FactSolver::mutateLocation(
    std::string_view locationPath,
    const std::vector<FactCondition> &ensures,
    const std::vector<FactPredicate> &ensuresPredicates) {
  invalidateLocation(locationPath);
  for (const auto &condition : ensures)
    addCondition(condition, true);
  for (const auto &predicate : ensuresPredicates)
    addPredicate(predicate, true);
  return satisfiable();
}

FactCheckResult checkFactFunction(const FactFunctionInput &input) {
  FactCheckResult result;
  FactSolver solver;
  for (const auto &requirement : input.preconditions)
    solver.addCondition(requirement, true);
  for (const auto &predicate : input.preconditionsPredicates)
    solver.addPredicate(predicate, true);
  if (!solver.satisfiable()) {
    result.diagnostics.push_back(
        {FactDiagnosticCode::ContradictoryRequires, input.name, input.span,
         "@Requires assumptions are contradictory"});
  }
  for (const auto &condition : input.ensures) {
    if (!solver.entailsCondition(condition)) {
      result.diagnostics.push_back(
          {FactDiagnosticCode::UnprovenEnsure, input.name, input.span,
           "@Ensures condition is not entailed by current facts"});
    }
  }
  for (const auto &predicate : input.ensuresPredicates) {
    if (solver.predicateTruth(predicate) != FactTruth::True) {
      result.diagnostics.push_back(
          {FactDiagnosticCode::UnprovenEnsure, input.name, input.span,
           "@Ensures predicate is not entailed by current facts"});
    }
  }
  if (input.noPanic) {
    for (const auto &obligation : input.obligations) {
      if (!solver.entailsCondition(obligation.condition)) {
        result.diagnostics.push_back(
            {FactDiagnosticCode::UnprovenNoPanic, input.name,
             obligation.span.valid() ? obligation.span : input.span,
             obligation.description.empty()
                 ? "@NoPanic proof obligation is not entailed"
                 : obligation.description});
      }
    }
    for (const auto &overflow : input.overflows) {
      if (!solver.proveNoOverflow(overflow.lhs, overflow.op, overflow.rhs,
                                  overflow.minimumResult,
                                  overflow.maximumResult)) {
        result.diagnostics.push_back(
            {FactDiagnosticCode::UnprovenNoPanic, input.name,
             overflow.span.valid() ? overflow.span : input.span,
             overflow.description.empty()
                 ? "@NoPanic arithmetic overflow is not proven impossible"
                 : overflow.description});
      }
    }
  }
  std::sort(result.diagnostics.begin(), result.diagnostics.end(),
            [](const auto &left, const auto &right) {
              return std::tie(left.function, left.span.file,
                              left.span.begin.offset, left.code, left.message) <
                     std::tie(right.function, right.span.file,
                              right.span.begin.offset, right.code,
                              right.message);
            });
  result.facts = std::move(solver);
  return result;
}

bool proveCallPreconditions(const FactSolver &callerFacts,
                            const FactFunctionInput &callee,
                            std::vector<FactCondition> *missing) {
  bool all = true;
  for (const auto &requirement : callee.preconditions) {
    if (callerFacts.entailsCondition(requirement))
      continue;
    all = false;
    if (missing != nullptr)
      missing->push_back(requirement);
  }
  for (const auto &predicate : callee.preconditionsPredicates) {
    if (callerFacts.predicateTruth(predicate) == FactTruth::True)
      continue;
    all = false;
  }
  return all;
}

void applyCallPostconditions(FactSolver &callerFacts,
                             const FactFunctionInput &callee,
                             std::string_view mutatedLocation) {
  if (mutatedLocation.empty()) {
    for (const auto &condition : callee.ensures)
      callerFacts.addCondition(condition, true);
    for (const auto &predicate : callee.ensuresPredicates)
      callerFacts.addPredicate(predicate, true);
    return;
  }
  callerFacts.mutateLocation(mutatedLocation, callee.ensures,
                             callee.ensuresPredicates);
}

} // namespace zeno::stage0::semantic
