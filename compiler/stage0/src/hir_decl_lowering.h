#pragma once

#include "lowering_context.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

namespace zeno::stage0::semantic {

enum class HirDeclDiagnosticSeverity : std::uint8_t { Warning, Error };

enum class HirDeclDiagnosticCode : std::uint8_t {
  InvalidPackageContext,
  InvalidGraph,
  DuplicateSourceId,
  DanglingEdge,
  InvalidEdgeRole,
  MultipleParents,
  DuplicateSymbol,
  UnresolvedSymbol,
  AmbiguousSymbol,
  MissingType,
  MissingPatternType,
  MissingInitializer,
  InvalidLiteral,
  InvalidMetadata,
  UnsupportedVariant,
  InternalInvariant,
};

struct HirDeclDiagnostic {
  HirDeclDiagnosticCode code = HirDeclDiagnosticCode::InvalidGraph;
  HirDeclDiagnosticSeverity severity = HirDeclDiagnosticSeverity::Error;
  SourceSpan span;
  std::optional<DeclarationId> declaration;
  std::optional<TypeId> type;
  std::optional<PatternId> pattern;
  std::string message;
};

enum class HirVisibility : std::uint8_t { Package, Public, Private };
enum class HirLayoutKind : std::uint8_t { Automatic, C, Source, Packed };

struct HirLayout {
  HirLayoutKind kind = HirLayoutKind::Automatic;
  std::optional<std::uint32_t> packedAlignment;

  auto operator<=>(const HirLayout &) const = default;
};

struct HirConstInitializerInput {
  HirConstValue value;
};

struct HirConstGenericInput {
  TypeId type;
  HirConstValue value;
};

struct HirLifetimeGenericInput {
  HirLifetimeKind kind = HirLifetimeKind::Inferred;
  std::uint32_t binder = 0;
};

using HirGenericArgumentInput =
    std::variant<TypeId, HirConstGenericInput, HirLifetimeGenericInput>;

// Information which is deliberately absent from typed_ast.h is supplied here,
// keyed by typed source ids. Lowering never consults parser compatibility data.
struct HirDeclarationInput {
  HirVisibility visibility = HirVisibility::Private;
  HirLayout layout;
  std::vector<std::string> attributes;
  bool trusted = false;
  bool isExtern = false;
  bool isAsync = false;
  bool variadic = false;
  bool mutableStatic = false;
  HirAbi abi = HirAbi::Zeno;
  std::optional<std::string> exportedSymbol;
  AccessMode parameterAccess = AccessMode::Read;
  HirBindingMode bindingMode = HirBindingMode::Value;
  std::optional<SymbolPath> importPath;
  std::optional<HirConstInitializerInput> initializer;
  std::optional<std::uint32_t> enumDiscriminant;
};

struct HirDeclPackageContext {
  std::string packageName;
  SymbolPath modulePath;
  SourceSpan moduleSpan;
  std::unordered_map<std::string, std::string> sources;
  std::unordered_map<std::string, HirDeclarationInput> declarations;
  std::unordered_map<std::string, std::vector<HirGenericArgumentInput>>
      genericArguments;
  std::unordered_map<std::string, TypeId> patternTypes;
  std::unordered_map<std::string, std::vector<std::string>> patternFieldNames;
};

struct HirResolverSymbol {
  SymbolPath path;
  DeclarationId source;
  DeclarationKind kind = DeclarationKind::Unknown;
  std::optional<DeclarationId> parent;
  std::optional<HirDeclarationId> hirDeclaration;
};

enum class HirSymbolResolutionKind : std::uint8_t {
  Found,
  NotFound,
  Ambiguous,
};

struct HirSymbolResolution {
  HirSymbolResolutionKind kind = HirSymbolResolutionKind::NotFound;
  const HirResolverSymbol *symbol = nullptr;
};

class HirResolverSymbolTable {
public:
  [[nodiscard]] const std::vector<HirResolverSymbol> &symbols() const;
  [[nodiscard]] const HirResolverSymbol *find(const DeclarationId &source) const;
  [[nodiscard]] HirSymbolResolution resolve(std::string_view name,
                                            const SymbolPath &scope) const;

private:
  friend struct HirDeclLoweringAccess;
  std::vector<HirResolverSymbol> symbols_;
};

enum class HirDeclarationRepresentation : std::uint8_t {
  Module,
  CoreDeclaration,
  FunctionMember,
  GenericParameter,
  Field,
  EnumVariant,
  EnumVariantField,
  ValueParameter,
  ErrorPlaceholder,
};

struct HirLoweredDeclaration {
  DeclarationId source;
  DeclarationKind kind = DeclarationKind::Unknown;
  SourceSpan span;
  SymbolPath symbol;
  std::optional<DeclarationId> parent;
  HirDeclarationRepresentation representation =
      HirDeclarationRepresentation::ErrorPlaceholder;
  std::optional<HirDeclarationId> hirDeclaration;
  std::optional<HirFunctionId> hirFunction;
  std::optional<HirTypeId> declaredType;
  std::optional<HirPatternId> pattern;
  std::vector<HirTypeId> relatedTypes;
  HirDeclarationInput semantics;
};

struct HirDeclLoweringVerification {
  std::size_t sourceDeclarations = 0;
  std::size_t representedDeclarations = 0;
  std::size_t sourceTypes = 0;
  std::size_t loweredTypes = 0;
  std::size_t sourcePatterns = 0;
  std::size_t loweredPatterns = 0;
  std::size_t duplicateSymbols = 0;
  std::size_t danglingHirReferences = 0;
  std::size_t errors = 0;

  [[nodiscard]] bool accepted() const;
};

struct HirDeclLoweringResult {
  HirModule module;
  HirResolverSymbolTable symbols;
  std::vector<HirLoweredDeclaration> declarations;
  std::unordered_map<std::string, HirDeclarationId> declarationIds;
  std::unordered_map<std::string, HirFunctionId> functionIds;
  std::unordered_map<std::string, HirTypeId> typeIds;
  std::unordered_map<std::string, HirPatternId> patternIds;
  std::vector<HirDeclDiagnostic> diagnostics;
  HirDeclLoweringVerification verification;

  [[nodiscard]] bool accepted() const;
};

[[nodiscard]] HirDeclLoweringResult lowerHirDeclarations(
    const DeclarationGraph &declarations, const TypeGraph &types,
    const PatternGraph &patterns, const HirDeclPackageContext &package);

[[nodiscard]] HirDeclLoweringVerification
verifyHirDeclLowering(const HirDeclLoweringResult &result);

} // namespace zeno::stage0::semantic
