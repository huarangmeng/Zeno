#include "../src/hir_decl_lowering.h"

#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>

namespace {

using namespace zeno::stage0;
using namespace zeno::stage0::semantic;

class TestFailure : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

void expect(bool condition, std::string_view message) {
  if (!condition)
    throw TestFailure(std::string(message));
}

AstOrigin origin(std::string owner = "pkg") {
  return {"HirDeclLoweringTest.zn", "pkg", std::move(owner), 1, 1};
}

SourceSpan moduleSpan() {
  return {"HirDeclLoweringTest.zn", {0, 1, 1}, {64, 1, 65}};
}

bool validDiagnosticSpan(const SourceSpan &span) {
  return !span.file.empty() && span.begin.line != 0 &&
         span.begin.column != 0 && span.end.line != 0 &&
         span.end.column != 0 && span.begin.offset <= span.end.offset;
}

DeclarationNode declaration(std::string id, DeclarationKind kind,
                            std::string name,
                            std::optional<TypeId> type = std::nullopt,
                            std::optional<PatternId> pattern = std::nullopt,
                            std::string owner = "pkg") {
  return {origin(std::move(owner)), {std::move(id)}, kind, std::move(name),
          std::move(type), std::move(pattern)};
}

DeclarationEdge declarationEdge(std::string parent, std::string child,
                                std::string role, std::size_t index) {
  return {origin(), {std::move(parent)}, {std::move(child)}, std::move(role),
          index};
}

DeclarationTypeEdge declarationTypeEdge(std::string parent, std::string child,
                                        std::string role,
                                        std::size_t index = 0) {
  return {origin(), {std::move(parent)}, {std::move(child)}, std::move(role),
          index};
}

TypeNode typeNode(std::string id, TypeKind kind, std::string name = {},
                  std::optional<std::size_t> length = std::nullopt,
                  bool mutableReference = false,
                  std::string owner = "pkg") {
  return {origin(std::move(owner)), {std::move(id)}, kind, std::move(name),
          length, mutableReference};
}

TypeEdge typeEdge(std::string parent, std::string child, std::string role,
                  std::size_t index = 0) {
  return {origin(), {std::move(parent)}, {std::move(child)}, std::move(role),
          index};
}

PatternNode patternNode(std::string id, PatternKind kind,
                        std::string name = {}, std::string literal = {},
                        std::string rangeEnd = {}, bool inclusive = false,
                        std::string owner = "main") {
  return {origin(std::move(owner)), {std::move(id)}, kind, std::move(name),
          std::move(literal), std::move(rangeEnd), inclusive};
}

PatternEdge patternEdge(std::string parent, std::string child,
                        std::string role, std::size_t index = 0) {
  return {origin(), {std::move(parent)}, {std::move(child)}, std::move(role),
          index};
}

HirDeclPackageContext packageContext() {
  HirDeclPackageContext package;
  package.packageName = "pkg";
  package.modulePath = SymbolPath{{"pkg"}};
  package.moduleSpan = moduleSpan();
  package.sources.emplace("HirDeclLoweringTest.zn", std::string(4096, 'x'));
  return package;
}

struct CompleteFixture {
  DeclarationGraph declarations;
  TypeGraph types;
  PatternGraph patterns;
  HirDeclPackageContext package = packageContext();
};

CompleteFixture completeFixture() {
  CompleteFixture fixture;

  fixture.types.nodes = {
      typeNode("t_i32", TypeKind::Path, "I32"),
      typeNode("t_point", TypeKind::Path, "Point"),
      typeNode("t_maybe", TypeKind::Path, "Maybe"),
      typeNode("t_generic", TypeKind::Generic, "T", std::nullopt, false,
               "Display"),
      typeNode("t_tuple", TypeKind::Tuple),
      typeNode("t_array", TypeKind::Array, {}, 4),
      typeNode("t_ref", TypeKind::Reference, {}, std::nullopt, true),
      typeNode("t_self", TypeKind::Self, {}, std::nullopt, false, "Display"),
      typeNode("t_unit", TypeKind::Unit),
  };
  fixture.types.edges = {
      typeEdge("t_tuple", "t_point", "element", 0),
      typeEdge("t_tuple", "t_i32", "element", 1),
      typeEdge("t_array", "t_i32", "element"),
      typeEdge("t_ref", "t_array", "referent"),
      typeEdge("t_generic", "t_i32", "bound"),
  };

  fixture.patterns.nodes = {
      patternNode("p_wild", PatternKind::Wildcard),
      patternNode("p_bind", PatternKind::Binding, "value"),
      patternNode("p_literal", PatternKind::Literal, {}, "42"),
      patternNode("p_tuple", PatternKind::Tuple),
      patternNode("p_struct", PatternKind::Struct, "Point"),
      patternNode("p_variant", PatternKind::Variant, "Maybe::Some"),
      patternNode("p_range", PatternKind::Range, {}, "0", "9", true),
      patternNode("p_or", PatternKind::Or),
  };
  fixture.patterns.edges = {
      patternEdge("p_tuple", "p_wild", "element", 0),
      patternEdge("p_tuple", "p_bind", "element", 1),
      patternEdge("p_struct", "p_bind", "field", 0),
      patternEdge("p_variant", "p_literal", "payload", 0),
      patternEdge("p_or", "p_range", "alternative", 0),
      patternEdge("p_or", "p_literal", "alternative", 1),
  };

  fixture.declarations.nodes = {
      declaration("d_module", DeclarationKind::Module, "pkg"),
      declaration("d_import", DeclarationKind::Import, "core::fmt"),
      declaration("d_const", DeclarationKind::Const, "LIMIT", TypeId{"t_i32"},
                  PatternId{"p_bind"}),
      declaration("d_static", DeclarationKind::Static, "SEED",
                  TypeId{"t_i32"}),
      declaration("d_enum", DeclarationKind::Enum, "Maybe"),
      declaration("d_struct", DeclarationKind::Struct, "Point"),
      declaration("d_interface", DeclarationKind::Interface, "Display"),
      declaration("d_impl", DeclarationKind::Impl, "PointDisplay"),
      declaration("d_function", DeclarationKind::Function, "main",
                  TypeId{"t_unit"}),
      declaration("d_alias", DeclarationKind::TypeAlias, "Points",
                  TypeId{"t_array"}),
      declaration("d_extern", DeclarationKind::Extern, "host_write",
                  TypeId{"t_unit"}),
      declaration("d_variant", DeclarationKind::EnumVariant, "Some",
                  std::nullopt, std::nullopt, "Maybe"),
      declaration("d_payload", DeclarationKind::EnumVariantPayload, "0",
                  TypeId{"t_generic"}, std::nullopt, "Maybe::Some"),
      declaration("d_variant_field", DeclarationKind::EnumVariantField,
                  "code", TypeId{"t_i32"}, std::nullopt, "Maybe::Some"),
      declaration("d_struct_field", DeclarationKind::StructField, "x",
                  TypeId{"t_i32"}, std::nullopt, "Point"),
      declaration("d_interface_field", DeclarationKind::InterfaceField,
                  "PREFIX", TypeId{"t_i32"}, std::nullopt, "Display"),
      declaration("d_interface_method", DeclarationKind::InterfaceMethod,
                  "show", TypeId{"t_unit"}, std::nullopt, "Display"),
      declaration("d_impl_method", DeclarationKind::ImplMethod, "show",
                  TypeId{"t_unit"}, std::nullopt, "PointDisplay"),
      declaration("d_impl_const", DeclarationKind::ImplConst, "PREFIX",
                  TypeId{"t_i32"}, std::nullopt, "PointDisplay"),
      declaration("d_destroy", DeclarationKind::Destroy, "destroy",
                  TypeId{"t_unit"}, std::nullopt, "PointDisplay"),
      declaration("d_value_param", DeclarationKind::ValueParameter, "arg",
                  TypeId{"t_i32"}, PatternId{"p_bind"}, "main"),
      declaration("d_receiver", DeclarationKind::ReceiverParameter, "self",
                  TypeId{"t_self"}, PatternId{"p_wild"}, "Display::show"),
      declaration("d_type_generic", DeclarationKind::TypeGenericParameter,
                  "T", std::nullopt, std::nullopt, "Display"),
      declaration("d_const_generic", DeclarationKind::ConstGenericParameter,
                  "N", TypeId{"t_i32"}, std::nullopt, "Point"),
  };

  constexpr std::array<std::string_view, 10> topLevel{
      "d_import", "d_const", "d_static", "d_enum", "d_struct",
      "d_interface", "d_impl", "d_function", "d_alias", "d_extern"};
  for (std::size_t index = 0; index < topLevel.size(); ++index)
    fixture.declarations.edges.push_back(declarationEdge(
        "d_module", std::string(topLevel[index]), "item", index));
  fixture.declarations.edges.insert(
      fixture.declarations.edges.end(),
      {declarationEdge("d_enum", "d_variant", "variant", 0),
       declarationEdge("d_variant", "d_payload", "payload", 0),
       declarationEdge("d_variant", "d_variant_field", "field", 1),
       declarationEdge("d_struct", "d_struct_field", "field", 0),
       declarationEdge("d_struct", "d_const_generic", "generic-parameter", 0),
       declarationEdge("d_interface", "d_interface_field", "field", 0),
       declarationEdge("d_interface", "d_interface_method", "method", 0),
       declarationEdge("d_interface", "d_type_generic", "generic-parameter",
                       0),
       declarationEdge("d_impl", "d_impl_method", "method", 0),
       declarationEdge("d_impl", "d_impl_const", "const", 0),
       declarationEdge("d_impl", "d_destroy", "destroy", 0),
       declarationEdge("d_function", "d_value_param", "parameter", 0),
       declarationEdge("d_interface_method", "d_receiver", "parameter", 0)});
  fixture.declarations.typeEdges = {
      declarationTypeEdge("d_impl", "t_point", "impl-target"),
      declarationTypeEdge("d_impl", "t_generic", "impl-interface"),
      declarationTypeEdge("d_type_generic", "t_i32", "generic-bound"),
  };

  fixture.package.declarations["d_import"].importPath =
      SymbolPath{{"core", "fmt"}};
  fixture.package.declarations["d_const"].visibility = HirVisibility::Public;
  fixture.package.declarations["d_const"].initializer =
      HirConstInitializerInput{HirConstValue{std::int64_t{42}}};
  fixture.package.declarations["d_static"].initializer =
      HirConstInitializerInput{HirConstValue{std::int64_t{1}}};
  fixture.package.declarations["d_static"].mutableStatic = true;
  fixture.package.declarations["d_struct"].visibility = HirVisibility::Public;
  fixture.package.declarations["d_struct"].layout = {HirLayoutKind::C,
                                                     std::nullopt};
  fixture.package.declarations["d_struct"].attributes = {"Layout"};
  fixture.package.declarations["d_extern"].trusted = true;
  fixture.package.declarations["d_extern"].isExtern = true;
  fixture.package.declarations["d_extern"].variadic = true;
  fixture.package.declarations["d_extern"].abi = HirAbi::C;
  fixture.package.declarations["d_impl_const"].initializer =
      HirConstInitializerInput{HirConstValue{std::int64_t{7}}};
  fixture.package.declarations["d_variant"].enumDiscriminant = 9;
  fixture.package.declarations["d_receiver"].parameterAccess =
      AccessMode::BorrowShared;
  fixture.package.declarations["d_receiver"].bindingMode = HirBindingMode::Ref;

  for (const auto &pattern : fixture.patterns.nodes)
    fixture.package.patternTypes.emplace(pattern.id.value, TypeId{"t_i32"});
  fixture.package.patternTypes["p_tuple"] = TypeId{"t_tuple"};
  fixture.package.patternTypes["p_struct"] = TypeId{"t_point"};
  fixture.package.patternTypes["p_variant"] = TypeId{"t_maybe"};
  fixture.package.patternFieldNames["p_struct"] = {"x"};
  fixture.package.genericArguments["t_point"] = {
      HirConstGenericInput{TypeId{"t_i32"}, HirConstValue{std::uint64_t{4}}}};
  return fixture;
}

const HirLoweredDeclaration &lowered(const HirDeclLoweringResult &result,
                                     std::string_view id) {
  const auto found = std::find_if(result.declarations.begin(),
                                  result.declarations.end(), [&](const auto &item) {
                                    return item.source.value == id;
                                  });
  if (found == result.declarations.end())
    throw TestFailure("lowered declaration not found");
  return *found;
}

bool hasDiagnostic(const HirDeclLoweringResult &result,
                   HirDeclDiagnosticCode code) {
  return std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
                     [&](const auto &item) { return item.code == code; });
}

void testCompleteLowering() {
  auto fixture = completeFixture();
  auto result = lowerHirDeclarations(fixture.declarations, fixture.types,
                                     fixture.patterns, fixture.package);
  if (!result.accepted()) {
    for (const auto &diagnostic : result.diagnostics)
      std::cerr << "diagnostic " << static_cast<int>(diagnostic.code) << ": "
                << diagnostic.message << '\n';
    std::cerr << "verification errors=" << result.verification.errors
              << " duplicates=" << result.verification.duplicateSymbols
              << " dangling=" << result.verification.danglingHirReferences
              << '\n';
  }
  expect(result.accepted(), "complete typed declaration surface should lower");
  expect(result.diagnostics.empty(), "complete lowering should be diagnostic-free");
  expect(result.declarations.size() == fixture.declarations.nodes.size(),
         "every declaration must have a lowering record");
  expect(result.module.types.size() == fixture.types.nodes.size() &&
             result.module.patterns.size() == fixture.patterns.nodes.size(),
         "every type and pattern must be lowered");
  expect(result.verification.sourceDeclarations == 24 &&
             result.verification.representedDeclarations == 24,
         "all DeclarationKind values used by typed AST should be represented");

  expect(lowered(result, "d_function").semantics.visibility == HirVisibility::Private,
         "unmarked functions must be file-private");
  const auto &structure = lowered(result, "d_struct");
  expect(structure.semantics.visibility == HirVisibility::Public &&
             structure.semantics.layout.kind == HirLayoutKind::C &&
             structure.semantics.attributes == std::vector<std::string>{"Layout"} &&
             structure.hirDeclaration.has_value(),
         "visibility, layout, attributes, and core struct id should survive");
  const auto &structPayload = std::get<HirStructDeclaration>(
      result.module.declarations[structure.hirDeclaration->value].payload);
  expect(structPayload.fields.size() == 1 &&
             structPayload.fields.front().name == "x" &&
             structPayload.genericParameters.size() == 1 &&
             structPayload.genericParameters.front().kind ==
                 HirGenericParameterKind::Const,
         "struct fields and const generics should lower in source order");

  const auto &enumeration = lowered(result, "d_enum");
  const auto &enumPayload = std::get<HirEnumDeclaration>(
      result.module.declarations[enumeration.hirDeclaration->value].payload);
  expect(enumPayload.variants.size() == 1 &&
             enumPayload.variants.front().discriminant == 9 &&
             enumPayload.variants.front().fields.size() == 2,
         "enum variants, payloads, named fields, and discriminants should lower");

  const auto &external = lowered(result, "d_extern");
  const auto &externalFunction =
      result.module.functions[external.hirFunction->value];
  expect(externalFunction.isExtern && externalFunction.abi == HirAbi::C &&
             external.semantics.trusted && external.semantics.variadic,
         "extern ABI, trust, and variadic contracts should survive");

  const auto &receiver = lowered(result, "d_receiver");
  expect(receiver.representation ==
             HirDeclarationRepresentation::ValueParameter &&
             receiver.pattern.has_value(),
         "receiver parameter should be represented and typed");
  const auto &receiverPattern =
      result.module.patterns[receiver.pattern->value].payload;
  expect(std::holds_alternative<HirWildcardPattern>(receiverPattern),
         "receiver pattern should retain its typed pattern payload");

  expect(std::holds_alternative<HirPrimitiveType>(result.module.types[0].payload) &&
             std::holds_alternative<HirNamedType>(result.module.types[1].payload) &&
             std::holds_alternative<HirInferredType>(result.module.types[3].payload) &&
             std::holds_alternative<HirTupleType>(result.module.types[4].payload) &&
             std::holds_alternative<HirArrayType>(result.module.types[5].payload) &&
             std::holds_alternative<HirReferenceType>(result.module.types[6].payload) &&
             std::holds_alternative<HirNamedType>(result.module.types[7].payload) &&
             std::holds_alternative<HirPrimitiveType>(result.module.types[8].payload),
         "every supported TypeKind should have an explicit HIR payload");

  expect(std::holds_alternative<HirStructPattern>(result.module.patterns[4].payload) &&
             std::holds_alternative<HirVariantPattern>(result.module.patterns[5].payload) &&
             std::holds_alternative<HirRangePattern>(result.module.patterns[6].payload) &&
             std::holds_alternative<HirOrPattern>(result.module.patterns[7].payload),
         "structured, variant, range, and or patterns should lower");

  const auto resolution =
      result.symbols.resolve("show", SymbolPath{{"pkg", "Display"}});
  expect(resolution.kind == HirSymbolResolutionKind::Found &&
             resolution.symbol->kind == DeclarationKind::InterfaceMethod,
         "lexical symbol resolution should prefer the nearest scope");
  expect(result.symbols.find(DeclarationId{"d_impl"}) != nullptr,
         "source declaration lookup should remain available");
  const auto imported =
      result.symbols.resolve("fmt", SymbolPath{{"pkg"}});
  expect(imported.kind == HirSymbolResolutionKind::Found &&
             imported.symbol->kind == DeclarationKind::Import,
         "a use declaration should bind the final path segment");
}

void testExplicitBridgeExport() {
  auto fixture = completeFixture();
  auto &function = fixture.package.declarations["d_function"];
  function.abi = HirAbi::BridgeC;
  function.visibility = HirVisibility::Public;
  const auto lower = [&] {
    return lowerHirDeclarations(fixture.declarations, fixture.types,
                                fixture.patterns, fixture.package);
  };
  expect(hasDiagnostic(lower(), HirDeclDiagnosticCode::InvalidMetadata),
         "a bridge requires an explicit export name");
  function.exportedSymbol = "runApp";
  const auto result = lower();
  const auto id = lowered(result, "d_function").hirFunction;
  expect(result.accepted() && id &&
             result.module.functions[id->value].exportedSymbol == "runApp",
         "public bridge exports must retain their external name");
  function.visibility = HirVisibility::Private;
  expect(hasDiagnostic(lower(), HirDeclDiagnosticCode::InvalidMetadata),
         "a file-private function cannot publish a bridge");
}

void testStructuredDiagnosticsAndPlaceholders() {
  auto package = packageContext();
  DeclarationGraph declarations;
  declarations.nodes = {
      declaration("module", DeclarationKind::Module, "pkg"),
      declaration("unknown", DeclarationKind::Unknown, "future"),
      declaration("use", DeclarationKind::Import, "missing"),
      declaration("extern", DeclarationKind::Extern, "host", TypeId{"unit"}),
      declaration("packed", DeclarationKind::Struct, "Packed"),
  };
  declarations.edges = {
      declarationEdge("module", "unknown", "item", 0),
      declarationEdge("module", "use", "item", 1),
      declarationEdge("module", "extern", "item", 2),
      declarationEdge("module", "packed", "item", 3),
      declarationEdge("packed", "extern", "field", 0),
      declarationEdge("module", "missing-child", "item", 4),
  };
  TypeGraph types;
  types.nodes = {typeNode("unit", TypeKind::Unit),
                 typeNode("future", TypeKind::Unknown)};
  types.edges = {typeEdge("unit", "future", "argument")};
  PatternGraph patterns;
  patterns.nodes = {patternNode("future-pattern", PatternKind::Unknown)};
  package.declarations["packed"].layout = {HirLayoutKind::Packed, 3};

  const auto result =
      lowerHirDeclarations(declarations, types, patterns, package);
  expect(!result.accepted(), "invalid typed graphs must be rejected");
  expect(result.declarations.size() == declarations.nodes.size() &&
             result.module.types.size() == types.nodes.size() &&
             result.module.patterns.size() == patterns.nodes.size(),
         "invalid variants must still produce explicit placeholders");
  expect(lowered(result, "unknown").representation ==
             HirDeclarationRepresentation::ErrorPlaceholder,
         "unknown declarations should be marked as placeholders");
  expect(hasDiagnostic(result, HirDeclDiagnosticCode::UnsupportedVariant) &&
             hasDiagnostic(result, HirDeclDiagnosticCode::InvalidEdgeRole) &&
             hasDiagnostic(result, HirDeclDiagnosticCode::DanglingEdge) &&
             hasDiagnostic(result, HirDeclDiagnosticCode::InvalidMetadata) &&
             hasDiagnostic(result, HirDeclDiagnosticCode::MissingPatternType),
         "all invalid surfaces should produce structured diagnostics");
  for (const auto &diagnostic : result.diagnostics)
    expect(validDiagnosticSpan(diagnostic.span),
           "every diagnostic should carry a valid span");
}

void testDuplicateSymbolsAndVerifier() {
  auto fixture = completeFixture();
  fixture.declarations.nodes.push_back(
      declaration("d_duplicate", DeclarationKind::Const, "LIMIT",
                  TypeId{"t_i32"}));
  fixture.declarations.edges.push_back(
      declarationEdge("d_module", "d_duplicate", "item", 10));
  fixture.package.declarations["d_duplicate"].initializer =
      HirConstInitializerInput{HirConstValue{std::int64_t{0}}};
  auto result = lowerHirDeclarations(fixture.declarations, fixture.types,
                                     fixture.patterns, fixture.package);
  expect(!result.accepted() &&
             hasDiagnostic(result, HirDeclDiagnosticCode::DuplicateSymbol) &&
             result.verification.duplicateSymbols == 1,
         "duplicate lexical symbols should be diagnosed and verified");
  expect(result.symbols.resolve("LIMIT", SymbolPath{{"pkg"}}).kind ==
             HirSymbolResolutionKind::Ambiguous,
         "duplicate symbols should resolve as ambiguous");

  auto clean = completeFixture();
  auto cleanResult = lowerHirDeclarations(clean.declarations, clean.types,
                                          clean.patterns, clean.package);
  cleanResult.declarations.front().declaredType = HirTypeId{999};
  const auto verification = verifyHirDeclLowering(cleanResult);
  expect(verification.danglingHirReferences == 1 && !verification.accepted(),
         "standalone verifier should detect dangling sidecar references");
}

} // namespace

int main() {
  try {
    testCompleteLowering();
    testExplicitBridgeExport();
    testStructuredDiagnosticsAndPlaceholders();
    testDuplicateSymbolsAndVerifier();
    std::cout << "hir declaration lowering tests passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "hir declaration lowering test failed: " << error.what()
              << '\n';
    return 1;
  }
}
