#pragma once

#include "semantic_driver.h"

#include <compare>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace zeno::stage0::semantic {

enum class PackageSemanticDiagnosticCode : std::uint8_t {
  InvalidGraph,
  DuplicateBinding,
  DanglingBinding,
  MissingPayload,
  InvalidChildRole,
  InvalidStatement,
  UnsupportedNode,
  InvalidControlContract,
  TypeMaterialization,
  LoweringContract,
  RuntimeCallResolution,
};

struct PackageSemanticDiagnostic {
  PackageSemanticDiagnosticCode code =
      PackageSemanticDiagnosticCode::InvalidGraph;
  std::string nodeId;
  SourceSpan span;
  std::string message;

  auto operator<=>(const PackageSemanticDiagnostic &) const = default;
};

struct PackageFunctionBodyBinding {
  DeclarationId function;
  StatementBodyId body;

  auto operator<=>(const PackageFunctionBodyBinding &) const = default;
};

struct PackageRuntimeFunctionBinding {
  HirFunctionId function;
  runtime::RuntimeSemanticId semanticId;
  runtime::RuntimeFunctionAbi abi;

  auto operator<=>(const PackageRuntimeFunctionBinding &) const = default;
};

struct PackageSemanticConfiguration {
  std::string packageName;
  SymbolPath modulePath;
  std::unordered_map<std::string, std::string> sources;
  std::vector<PackageFunctionBodyBinding> functionBodies;
  std::vector<DeclarationId> cAbiFunctions;
};

// Owns every graph and callback captured by the production semantic request.
// Callers can therefore build the input and run it after their parser-owned
// graph storage has gone out of scope.
struct PackageSemanticInput {
  DeclarationGraph declarations;
  TypeGraph types;
  PatternGraph patterns;
  ExpressionGraph expressions;
  StatementGraph statements;
  ControlGraph controls;
  SourceGraph sources;
  HirDeclPackageContext package;
  HirExpressionResolvers expressionResolvers;
  SemanticDriverOptions driverOptions;
  std::vector<PackageRuntimeFunctionBinding> runtimeFunctions;
  std::vector<PackageSemanticDiagnostic> diagnostics;

  [[nodiscard]] bool accepted() const { return diagnostics.empty(); }
  [[nodiscard]] std::optional<SemanticDriverResult> run() const;
};

// Control statements are consumed only through typed graph relations. `if` and
// `while` require condition expression edges plus then/else/body edges. A
// propagating `try` requires operand, condition, value[0], value[1], a success
// PatternId, and a then body. `for` and `match` consume ControlGraph relations;
// no compatibility fact or source-text fallback participates in lowering.
[[nodiscard]] PackageSemanticInput
buildPackageSemanticInput(const DeclarationGraph &declarations,
                          const TypeGraph &types, const PatternGraph &patterns,
                          const ExpressionGraph &expressions,
                          const StatementGraph &statements,
                          const ControlGraph &controls,
                          PackageSemanticConfiguration configuration);

[[nodiscard]] PackageSemanticInput
buildPackageSemanticInput(const DeclarationGraph &declarations,
                          const TypeGraph &types, const PatternGraph &patterns,
                          const ExpressionGraph &expressions,
                          const StatementGraph &statements,
                          PackageSemanticConfiguration configuration);

} // namespace zeno::stage0::semantic
