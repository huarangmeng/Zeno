#pragma once

#include "typed_ast.h"

#include <compare>
#include <cstdint>
#include <string>
#include <vector>

namespace zeno::stage0::semantic {

enum class PackageTypeDiagnosticCode : std::uint8_t {
  InvalidGraph,
  DuplicateScopedId,
  AmbiguousReference,
  MissingType,
  TypeMismatch,
  InvalidChildRole,
  UnknownBinding,
  UnknownCallable,
  UnknownAggregate,
  UnsupportedInference,
};

struct PackageTypeDiagnostic {
  PackageTypeDiagnosticCode code = PackageTypeDiagnosticCode::InvalidGraph;
  AstOrigin origin;
  std::string nodeId;
  std::string message;

  auto operator<=>(const PackageTypeDiagnostic &) const = default;
};

struct ScopedTypeId {
  std::string file;
  std::string module;
  std::string owner;
  TypeId id;

  auto operator<=>(const ScopedTypeId &) const = default;
};

struct PackageTypeCanonicalization {
  ScopedTypeId source;
  ScopedTypeId canonical;

  auto operator<=>(const PackageTypeCanonicalization &) const = default;
};

struct PackageTypeMaterializationResult {
  DeclarationGraph declarations;
  TypeGraph types;
  PatternGraph patterns;
  ExpressionGraph expressions;
  StatementGraph statements;
  std::vector<PackageTypeCanonicalization> canonicalizations;
  std::vector<PackageTypeDiagnostic> diagnostics;

  [[nodiscard]] bool accepted() const { return diagnostics.empty(); }
};

// Materializes production TypeIds from structured typed-AST payloads only.
// Legacy fact/source text and compatibility role strings on expression and
// pattern edges are deliberately outside this contract.
[[nodiscard]] PackageTypeMaterializationResult
materializePackageTypes(const DeclarationGraph &declarations,
                        const TypeGraph &types, const PatternGraph &patterns,
                        const ExpressionGraph &expressions,
                        const StatementGraph &statements);

} // namespace zeno::stage0::semantic
