#pragma once

#include "mir.h"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace zeno::stage0::semantic {

enum class MirValueDiagnosticCode {
  Unsupported,
  MissingExpression,
  MissingResolver,
  UnresolvedLocal,
  UnresolvedTemporary,
  InvalidPlace,
  InvalidCall,
};

struct MirValueDiagnostic {
  MirValueDiagnosticCode code = MirValueDiagnosticCode::Unsupported;
  HirExpressionId expression;
  SourceSpan span;
  std::string message;

  auto operator<=>(const MirValueDiagnostic &) const = default;
};

struct MirValueResolvers {
  std::function<std::optional<MirLocalId>(std::uint32_t)> local;
  // Supplies storage for already scheduled non-operand expressions and call
  // results. The value lowering layer never invents a local silently.
  std::function<std::optional<MirLocalId>(HirExpressionId, HirTypeId)>
      temporary;
  std::function<std::optional<HirFunctionId>(HirDeclarationId)> function;
  std::function<std::optional<MirAggregateKind>(HirDeclarationId)>
      aggregateKind;
};

template <typename T> struct MirValueLoweringResult {
  std::optional<T> value;
  std::vector<MirValueDiagnostic> diagnostics;

  [[nodiscard]] bool accepted() const {
    return value.has_value() && diagnostics.empty();
  }
};

struct MirCallSite {
  MirBasicBlockId next;
  std::optional<MirBasicBlockId> cleanup;
  std::optional<MirPlace> destination;
};

[[nodiscard]] MirValueLoweringResult<MirPlace>
lowerMirPlace(const HirModule &module, HirExpressionId expression,
              AccessMode access, const MirValueResolvers &resolvers);

[[nodiscard]] MirValueLoweringResult<MirRvalue>
lowerMirRvalue(const HirModule &module, HirExpressionId expression,
               const MirValueResolvers &resolvers);

[[nodiscard]] MirValueLoweringResult<MirAssignStatement>
lowerMirAssignment(const HirModule &module, HirExpressionId expression,
                   const MirValueResolvers &resolvers);

[[nodiscard]] MirValueLoweringResult<MirCallTerminator>
lowerMirCallTerminator(const HirModule &module, HirExpressionId expression,
                       const MirCallSite &site,
                       const MirValueResolvers &resolvers);

} // namespace zeno::stage0::semantic
