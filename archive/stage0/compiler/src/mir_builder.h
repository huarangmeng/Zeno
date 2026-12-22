#pragma once

#include "mir.h"

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace zeno::stage0::semantic {

enum class MirEnumTemplateKind : std::uint8_t { Other, Option, Result };

// Metadata produced by source lowering that is not representable in the
// frozen HIR schema (variant identities for patterns, enum templates).
struct MirBuildContext {
  std::unordered_map<std::uint32_t, MirEnumTemplateKind> enumKinds;
  // HirPatternId -> variant index inside the enum declaration carried by
  // HirVariantPattern::variant.
  std::unordered_map<std::uint32_t, std::uint32_t> patternVariantIndex;
  // HirExpressionId -> expression is wrapping arithmetic (never panics).
  std::unordered_set<std::uint32_t> wrappingExpressions;
  // HirFunctionId values that are synthetic destroy functions.
  std::unordered_set<std::uint32_t> destroyFunctions;
};

struct MirBuildDiagnostic {
  std::string code = "E0901";
  SourceSpan span;
  std::string message;
};

struct MirBuildResult {
  std::optional<MirFunction> function;
  std::vector<MirBuildDiagnostic> diagnostics;

  [[nodiscard]] bool accepted() const {
    return function.has_value() && diagnostics.empty();
  }
};

// Lowers one typed HIR function body into a verified-shape MIR CFG with
// cleanup edges, borrow loans, drop flags, pattern destructuring, `?` branches,
// loops, closures (already lowered to declaration expressions) and examples.
[[nodiscard]] MirBuildResult buildMirFunction(const HirModule &module,
                                              const HirFunction &function,
                                              const MirBuildContext &context = {});

} // namespace zeno::stage0::semantic
