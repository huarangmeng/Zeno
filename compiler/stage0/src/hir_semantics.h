#pragma once

#include "hir.h"

#include <optional>
#include <vector>

namespace zeno::stage0::semantic {

struct HirTypeFacts {
  HirViewKind view = HirViewKind::None;
  bool copy = true;
  bool scalar = false;
  bool escapable = true;

  auto operator<=>(const HirTypeFacts &) const = default;
};

// Structural classification over semantic HIR. Builtin roles and declaration
// metadata are explicit; spelling of user declarations never affects the
// result. Generic instances inherit the strongest view category of their type
// arguments so aliases, tuples and wrappers cannot bypass view restrictions.
[[nodiscard]] HirTypeFacts queryHirTypeFacts(const HirModule &module,
                                             HirTypeId type);
[[nodiscard]] HirViewKind hirViewKind(const HirModule &module, HirTypeId type);
[[nodiscard]] bool hirIsCopy(const HirModule &module, HirTypeId type);
[[nodiscard]] bool hirIsScalar(const HirModule &module, HirTypeId type);
[[nodiscard]] bool hirIsEscapable(const HirModule &module, HirTypeId type);
[[nodiscard]] bool hirTypeContainsView(const HirModule &module,
                                       HirTypeId type);

[[nodiscard]] HirBuiltinTypeRole
hirBuiltinRoleOfDeclaration(const HirDeclaration &declaration);
[[nodiscard]] bool isProjectionWrapper(HirBuiltinTypeRole role);

// Box<T>, Shared<T> and MutexGuard<T> automatically project members to
// `.value`. Returns the inner T and whether reads through the projection are
// always read-only (Shared<T>).
[[nodiscard]] std::optional<HirTypeId>
hirProjectedValueType(const HirModule &module, HirTypeId type,
                      bool *alwaysReadOnly = nullptr);

// Effective `from` summary. Explicit sources are returned unchanged; otherwise
// the signature-only default rules from SAFETY.md are applied.
[[nodiscard]] std::vector<HirSourcePath>
defaultHirReturnSources(const HirModule &module, const HirFunction &function);
[[nodiscard]] std::vector<HirSourcePath>
effectiveHirReturnSources(const HirModule &module, const HirFunction &function);

[[nodiscard]] bool hirFunctionReturnsView(const HirModule &module,
                                          const HirFunction &function);

} // namespace zeno::stage0::semantic
