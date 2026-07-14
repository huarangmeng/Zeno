#pragma once

#include "lowering_context.h"

#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace zeno::stage0::semantic {

enum class HirPatternDiagnosticCode {
  Unsupported,
  MissingNode,
  DuplicateNode,
  Cycle,
  MissingChild,
  UnexpectedChild,
  InvalidChild,
  DuplicateChildIndex,
  MissingResolver,
  UnresolvedPayload,
  InvalidPayload,
  DuplicateBinding,
  InconsistentOrBindings,
  MissingStatementBody,
  AmbiguousStatementBody,
  InvalidPatternContext,
  RefutablePattern,
};

struct HirPatternDiagnostic {
  HirPatternDiagnosticCode code = HirPatternDiagnosticCode::Unsupported;
  PatternId pattern;
  PatternKind kind = PatternKind::Unknown;
  std::optional<StatementId> statement;
  AstOrigin origin;
  std::string role;
  std::string message;

  auto operator<=>(const HirPatternDiagnostic &) const = default;
};

enum class HirPatternLiteralPart { Value, RangeLower, RangeUpper };

struct HirResolvedPatternBinding {
  std::uint32_t local = 0;
  HirBindingMode mode = HirBindingMode::Value;
  AccessMode access = AccessMode::Read;

  auto operator<=>(const HirResolvedPatternBinding &) const = default;
};

struct HirResolvedTuplePattern {
  std::optional<std::uint32_t> restIndex;

  auto operator<=>(const HirResolvedTuplePattern &) const = default;
};

struct HirResolvedPatternField {
  std::size_t edgeIndex = 0;
  std::string name;
  std::uint32_t declarationIndex = 0;
  bool shorthand = false;

  auto operator<=>(const HirResolvedPatternField &) const = default;
};

struct HirResolvedStructPattern {
  HirDeclarationId declaration;
  std::vector<HirGenericArgument> genericArguments;
  std::vector<HirResolvedPatternField> fields;
  bool hasRest = false;

  auto operator<=>(const HirResolvedStructPattern &) const = default;
};

struct HirResolvedVariantElement {
  std::size_t edgeIndex = 0;
  std::optional<std::string> fieldName;
  std::uint32_t declarationIndex = 0;
  bool shorthand = false;

  auto operator<=>(const HirResolvedVariantElement &) const = default;
};

struct HirResolvedVariantPattern {
  HirDeclarationId variant;
  std::vector<HirGenericArgument> genericArguments;
  std::vector<HirResolvedVariantElement> elements;

  auto operator<=>(const HirResolvedVariantPattern &) const = default;
};

struct HirPatternResolvers {
  std::function<std::optional<SourceSpan>(const PatternNode &)> span;
  std::function<std::optional<HirTypeId>(const PatternNode &)> type;
  std::function<std::optional<HirConstValue>(const PatternNode &,
                                             HirPatternLiteralPart)>
      literal;
  std::function<std::optional<HirResolvedPatternBinding>(const PatternNode &)>
      binding;
  std::function<std::optional<HirResolvedTuplePattern>(const PatternNode &)>
      tuple;
  std::function<std::optional<HirResolvedStructPattern>(const PatternNode &)>
      structure;
  std::function<std::optional<HirResolvedVariantPattern>(const PatternNode &)>
      variant;
};

enum class HirPatternRefutability { Irrefutable, Refutable };

struct HirPatternBinding {
  PatternId source;
  HirPatternId pattern;
  std::string name;
  std::uint32_t local = 0;
  HirBindingMode mode = HirBindingMode::Value;
  AccessMode access = AccessMode::Read;

  auto operator<=>(const HirPatternBinding &) const = default;
};

enum class HirPatternScopeKind {
  RemainderOfBody,
  ChildBody,
  GuardAndChildBody,
};

struct HirPatternScope {
  StatementId statement;
  StatementKind context = StatementKind::Unknown;
  HirPatternId pattern;
  HirPatternRefutability refutability = HirPatternRefutability::Refutable;
  HirPatternScopeKind kind = HirPatternScopeKind::ChildBody;
  StatementBodyId body;
  std::size_t firstStatementIndex = 0;
  bool visibleInGuard = false;
  std::vector<HirPatternBinding> bindings;

  auto operator<=>(const HirPatternScope &) const = default;
};

struct HirPatternLoweringResult {
  std::optional<HirPatternId> pattern;
  std::optional<HirPatternRefutability> refutability;
  std::vector<HirPatternBinding> bindings;
  std::vector<HirPatternDiagnostic> diagnostics;

  [[nodiscard]] bool accepted() const {
    return pattern.has_value() && refutability.has_value() &&
           diagnostics.empty();
  }
};

struct HirPatternGraphLoweringResult {
  std::unordered_map<std::string, HirPatternId> patterns;
  std::unordered_map<std::string, HirPatternRefutability> refutability;
  std::vector<HirPatternBinding> bindings;
  std::vector<HirPatternScope> scopes;
  std::vector<HirPatternDiagnostic> diagnostics;

  [[nodiscard]] bool accepted() const { return diagnostics.empty(); }
};

// Resolvers are the only semantic payload boundary. Opaque parser metadata is
// intentionally absent from this API.
[[nodiscard]] HirPatternLoweringResult
lowerHirPattern(const PatternGraph &patterns, const PatternId &root,
                LoweringContext &context, const HirPatternResolvers &resolvers);

// Lowers every PatternGraph node and derives lexical binding scopes solely
// from typed patternId, StatementEdge, and StatementBodyEdge relations.
[[nodiscard]] HirPatternGraphLoweringResult
lowerHirPatterns(const PatternGraph &patterns, const StatementGraph &statements,
                 LoweringContext &context,
                 const HirPatternResolvers &resolvers);

} // namespace zeno::stage0::semantic
