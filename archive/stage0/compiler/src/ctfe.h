#pragma once

#include "mir.h"

#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace zeno::stage0::semantic {

struct CtfeValue;

// HirConstValue is deliberately scalar. CTFE keeps aggregate values here so
// the semantic IR contract does not need to grow runtime-oriented containers.
struct CtfeAggregateValue {
  MirAggregateKind kind = MirAggregateKind::Tuple;
  std::optional<HirDeclarationId> declaration;
  std::uint32_t variantIndex = 0;
  std::uint64_t discriminant = 0;
  std::vector<CtfeValue> fields;

  bool operator==(const CtfeAggregateValue &) const = default;
};

using CtfeValuePayload =
    std::variant<HirUnitValue, HirNullValue, bool, std::int64_t,
                 std::uint64_t, double, char32_t, std::string,
                 CtfeAggregateValue>;

struct CtfeValue {
  HirTypeId type;
  CtfeValuePayload payload;

  [[nodiscard]] bool scalar() const;
  [[nodiscard]] std::optional<HirConstValue> asHirConst() const;

  bool operator==(const CtfeValue &) const = default;
};

[[nodiscard]] CtfeValue makeCtfeValue(HirTypeId type, HirConstValue value);

enum class CtfeDiagnosticCode : std::uint8_t {
  MissingFunction,
  MissingBlock,
  InvalidArgumentCount,
  TypeMismatch,
  UninitializedValue,
  UseAfterMove,
  Overflow,
  DivideByZero,
  InvalidShift,
  IndexOutOfBounds,
  StepLimitExceeded,
  RecursionLimitExceeded,
  Panic,
  Unreachable,
  ForbiddenCall,
  InvalidControlFlow,
  UnsupportedOperation,
};

struct CtfeStackFrame {
  HirFunctionId function;
  std::string name;
  SourceSpan callSite;

  auto operator<=>(const CtfeStackFrame &) const = default;
};

struct CtfeDiagnostic {
  CtfeDiagnosticCode code = CtfeDiagnosticCode::UnsupportedOperation;
  SourceSpan span;
  std::string message;
  std::vector<CtfeStackFrame> callStack;

  auto operator<=>(const CtfeDiagnostic &) const = default;
};

struct CtfeOptions {
  std::size_t stepLimit = 1'000'000;
  std::size_t callDepthLimit = 1'024;

  auto operator<=>(const CtfeOptions &) const = default;
};

struct CtfeResult {
  std::optional<CtfeValue> value;
  std::vector<CtfeDiagnostic> diagnostics;
  std::size_t steps = 0;

  [[nodiscard]] bool accepted() const {
    return value.has_value() && diagnostics.empty();
  }
};

class CtfeInterpreter {
public:
  explicit CtfeInterpreter(const SemanticIrModule &module,
                           CtfeOptions options = {});

  [[nodiscard]] CtfeResult
  evaluate(HirFunctionId function,
           const std::vector<CtfeValue> &arguments = {}) const;

  [[nodiscard]] CtfeResult
  evaluate(const MirFunction &function,
           const std::vector<CtfeValue> &arguments = {}) const;

private:
  const SemanticIrModule &module_;
  CtfeOptions options_;
};

[[nodiscard]] CtfeResult
evaluateCtfe(const SemanticIrModule &module, HirFunctionId function,
             const std::vector<CtfeValue> &arguments = {},
             CtfeOptions options = {});

} // namespace zeno::stage0::semantic
