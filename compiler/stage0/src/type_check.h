#pragma once

#include "hir.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zeno::stage0::semantic {

enum class TypeCheckDiagnosticSeverity : std::uint8_t { Warning, Error };

enum class TypeCheckDiagnosticCode : std::uint8_t {
  DuplicateSymbol,
  UnresolvedSymbol,
  DanglingReference,
  TypeMismatch,
  CannotInfer,
  InvalidOperand,
  InvalidCall,
  ArityMismatch,
  InvalidGenericArgument,
  InvalidMember,
  InvalidLiteral,
  InvalidReturn,
  UnsupportedHir,
  InternalInvariant,
  // v0.3 view, source and contract diagnostics.
  InvalidViewPlacement,
  ExclusiveViewInSharedView,
  ViewInEscapableField,
  InvalidFromSource,
  MissingFrom,
  ReturnSourceOutOfBounds,
  LocalViewEscape,
  GuardViewEscape,
  InvalidReturnMode,
  InvalidBorrowBinding,
  MissingWritableAccess,
  MissingMove,
  InvalidAwait,
  GuardAcrossSuspend,
  LocalViewAcrossSuspend,
  InvalidAnnotation,
  MisplacedMay,
  DuplicateAnnotation,
  ConflictingAnnotation,
};

// Stable spec error code (E....) associated with a type-check diagnostic.
[[nodiscard]] std::string_view
typeCheckDiagnosticErrorCode(TypeCheckDiagnosticCode code);

struct TypeCheckDiagnostic {
  TypeCheckDiagnosticCode code = TypeCheckDiagnosticCode::InternalInvariant;
  TypeCheckDiagnosticSeverity severity = TypeCheckDiagnosticSeverity::Error;
  SourceSpan span;
  std::optional<HirDeclarationId> hirDeclaration;
  std::optional<HirTypeId> hirType;
  std::optional<HirExpressionId> hirExpression;
  std::string message;
};

enum class TypeCheckSymbolKind : std::uint8_t {
  Declaration,
  Function,
  Local,
};

struct TypeCheckSymbol {
  std::string name;
  TypeCheckSymbolKind kind = TypeCheckSymbolKind::Declaration;
  std::optional<HirDeclarationId> declaration;
  std::optional<HirFunctionId> function;
  std::optional<std::uint32_t> local;
  std::optional<HirTypeId> type;
};

class TypeCheckSymbolTable {
public:
  [[nodiscard]] const std::vector<TypeCheckSymbol> &symbols() const;
  [[nodiscard]] const TypeCheckSymbol *resolve(std::string_view name) const;
  [[nodiscard]] const TypeCheckSymbol *find(HirDeclarationId declaration) const;
  [[nodiscard]] const TypeCheckSymbol *find(HirFunctionId function) const;
  [[nodiscard]] const TypeCheckSymbol *findLocal(std::uint32_t local) const;

private:
  friend struct TypeCheckAccess;
  std::vector<TypeCheckSymbol> symbols_;
};

struct TypeCheckOptions {};

struct TypeUnificationResult {
  bool compatible = false;
  HirTypeId left;
  HirTypeId right;
  std::map<std::uint32_t, HirTypeId> inferredTypes;
  std::string reason;
};

// Performs structural unification over semantic HIR types. Inferred-type
// variables are returned as substitutions and no HirModule nodes are mutated.
[[nodiscard]] TypeUnificationResult unifyHirTypes(
    const HirModule &module, HirTypeId left, HirTypeId right,
    std::map<std::uint32_t, HirTypeId> initial = {});

struct TypeCheckResult {
  TypeCheckSymbolTable symbols;
  std::map<std::uint32_t, HirTypeId> inferredTypes;
  std::map<std::uint32_t, HirTypeId> expressionTypes;
  std::vector<TypeCheckDiagnostic> diagnostics;

  [[nodiscard]] bool accepted() const;
};

[[nodiscard]] TypeCheckResult
checkTypes(const HirModule &module, const TypeCheckOptions &options = {});

} // namespace zeno::stage0::semantic
