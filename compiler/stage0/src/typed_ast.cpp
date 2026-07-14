#include "typed_ast.h"

#include <iterator>
#include <map>
#include <set>
#include <tuple>
#include <type_traits>

namespace zeno::stage0 {
namespace {

using ScopedId = std::tuple<std::string, std::string, std::string, std::string>;
using CrossGraphId = std::tuple<std::string, std::string, std::string>;
using ControlKey =
    std::tuple<std::string, std::string, std::string, std::string, std::string>;

ScopedId scopedId(const AstOrigin &origin, std::string_view id) {
  return {origin.file, origin.module, origin.owner, std::string(id)};
}

CrossGraphId crossGraphId(const AstOrigin &origin, std::string_view id) {
  return {origin.file, origin.module, std::string(id)};
}

ControlKey controlKey(const AstOrigin &origin, const ControlId &id) {
  return std::visit(
      [&](const auto &value) {
        using Id = std::decay_t<decltype(value)>;
        return ControlKey{
            std::is_same_v<Id, ExpressionId> ? "expression" : "statement",
            origin.file, origin.module, origin.owner, value.value};
      },
      id);
}

bool hasPrefix(std::string_view value, std::string_view prefix) {
  return value.size() >= prefix.size() &&
         value.substr(0, prefix.size()) == prefix;
}

template <typename Edge>
std::size_t duplicateRoleIndexes(const std::vector<Edge> &edges,
                                 const std::set<ScopedId> &parentKeys) {
  std::map<ScopedId,
           std::map<std::string, std::map<std::size_t, std::size_t>>>
      indexes;
  for (const auto &edge : edges) {
    const ScopedId parentKey = scopedId(edge.origin, edge.parent.value);
    if (parentKeys.contains(parentKey))
      ++indexes[parentKey][edge.role][edge.index];
  }

  std::size_t duplicates = 0;
  for (const auto &[parent, roles] : indexes) {
    static_cast<void>(parent);
    for (const auto &[role, roleIndexes] : roles) {
      static_cast<void>(role);
      for (const auto &[index, count] : roleIndexes) {
        static_cast<void>(index);
        if (count > 1)
          duplicates += count - 1;
      }
    }
  }
  return duplicates;
}

} // namespace

bool ExpressionGraphVerification::accepted() const {
  return zeno::stage0::accepted(*this);
}

bool ExpressionGraphVerification::topologyAccepted() const {
  return danglingParents == 0 && danglingChildren == 0 && nodeIdCollisions == 0;
}

bool ExpressionGraphVerification::assignmentShapesAccepted() const {
  return malformedAssignments == 0;
}

bool StatementGraphVerification::accepted() const {
  return zeno::stage0::accepted(*this);
}

bool StatementGraphVerification::topologyAccepted() const {
  return danglingParents == 0 && danglingChildren == 0 &&
         nodeIdCollisions == 0;
}

bool StatementGraphVerification::statementIndexesAccepted() const {
  return duplicateStatementIndexes == 0;
}

bool DeclarationGraphVerification::accepted() const {
  return zeno::stage0::accepted(*this);
}

bool DeclarationGraphVerification::topologyAccepted() const {
  return danglingParents == 0 && danglingChildren == 0 &&
         nodeIdCollisions == 0 && duplicateChildIndexes == 0;
}

bool DeclarationGraphVerification::shapesAccepted() const {
  return malformedNodes == 0;
}

bool TypeGraphVerification::accepted() const {
  return zeno::stage0::accepted(*this);
}

bool TypeGraphVerification::topologyAccepted() const {
  return danglingParents == 0 && danglingChildren == 0 &&
         nodeIdCollisions == 0 && duplicateChildIndexes == 0;
}

bool TypeGraphVerification::shapesAccepted() const {
  return malformedNodes == 0;
}

bool PatternGraphVerification::accepted() const {
  return zeno::stage0::accepted(*this);
}

bool PatternGraphVerification::topologyAccepted() const {
  return danglingParents == 0 && danglingChildren == 0 &&
         nodeIdCollisions == 0 && duplicateChildIndexes == 0;
}

bool PatternGraphVerification::shapesAccepted() const {
  return malformedNodes == 0;
}

bool ControlGraphVerification::accepted() const {
  return zeno::stage0::accepted(*this);
}

bool ControlGraphVerification::referencesAccepted() const {
  return danglingControls == 0 && danglingExpressions == 0 &&
         danglingPatterns == 0 && danglingBodies == 0 &&
         danglingMatchParents == 0;
}

bool ControlGraphVerification::uniquenessAccepted() const {
  return duplicateForControls == 0 && duplicateMatchControls == 0 &&
         duplicateMatchArmIds == 0 && duplicateMatchArmIndexes == 0;
}

bool ControlGraphVerification::shapesAccepted() const {
  return malformedRelations == 0 && missingForRelations == 0 &&
         missingMatchRelations == 0 && missingMatchArmRelations == 0;
}

bool SourceGraphVerification::accepted() const {
  return zeno::stage0::accepted(*this);
}

bool SourceGraphVerification::topologyAccepted() const {
  return danglingParents == 0 && danglingChildren == 0 &&
         nodeIdCollisions == 0 && duplicateChildIndexes == 0;
}

bool SourceGraphVerification::referencesAccepted() const {
  return danglingExpressions == 0 && danglingStatements == 0 &&
         danglingBodies == 0 && danglingDeclarations == 0 &&
         danglingTypes == 0 && danglingPatterns == 0;
}

bool TypedAstGraphVerification::accepted() const {
  return zeno::stage0::accepted(*this);
}

bool accepted(const ExpressionGraphVerification &verification) {
  return verification.topologyAccepted() &&
         verification.assignmentShapesAccepted();
}

bool accepted(const StatementGraphVerification &verification) {
  return verification.topologyAccepted() &&
         verification.statementIndexesAccepted();
}

bool accepted(const DeclarationGraphVerification &verification) {
  return verification.topologyAccepted() && verification.shapesAccepted();
}

bool accepted(const TypeGraphVerification &verification) {
  return verification.topologyAccepted() && verification.shapesAccepted();
}

bool accepted(const PatternGraphVerification &verification) {
  return verification.topologyAccepted() && verification.shapesAccepted();
}

bool accepted(const ControlGraphVerification &verification) {
  return verification.referencesAccepted() &&
         verification.uniquenessAccepted() && verification.shapesAccepted();
}

bool accepted(const SourceGraphVerification &verification) {
  return verification.topologyAccepted() && verification.referencesAccepted();
}

bool accepted(const TypedAstGraphVerification &verification) {
  return verification.declarations.accepted() &&
         verification.statements.accepted() &&
         verification.expressions.accepted() && verification.types.accepted() &&
         verification.patterns.accepted() && verification.controls.accepted() &&
         verification.danglingDeclarationTypes == 0 &&
         verification.danglingDeclarationPatterns == 0 &&
         verification.danglingStatementTypes == 0 &&
         verification.danglingStatementPatterns == 0 &&
         verification.danglingDeclarationTypeEdges == 0 &&
         verification.danglingStatementExpressions == 0 &&
         verification.danglingStatementBodies == 0 &&
         verification.duplicateDeclarationTypeRoleIndexes == 0 &&
         verification.duplicateStatementExpressionRoleIndexes == 0 &&
         verification.duplicateStatementBodyRoleIndexes == 0;
}

ExpressionKind classifyExpressionFact(std::string_view fact) {
  if (hasPrefix(fact, "assignment:"))
    return ExpressionKind::Assignment;
  if (hasPrefix(fact, "binary:"))
    return ExpressionKind::Binary;
  if (hasPrefix(fact, "compare:"))
    return ExpressionKind::Compare;
  if (hasPrefix(fact, "name:"))
    return ExpressionKind::Name;
  if (hasPrefix(fact, "int-literal:"))
    return ExpressionKind::LiteralInt;
  if (hasPrefix(fact, "float-literal:"))
    return ExpressionKind::LiteralFloat;
  if (hasPrefix(fact, "bool-literal:"))
    return ExpressionKind::LiteralBool;
  if (fact == "char-literal")
    return ExpressionKind::LiteralChar;
  if (fact == "string-literal")
    return ExpressionKind::LiteralString;
  if (hasPrefix(fact, "method-call:"))
    return ExpressionKind::MethodCall;
  if (hasPrefix(fact, "type-static-call:"))
    return ExpressionKind::TypeStaticCall;
  if (hasPrefix(fact, "call:") || fact == "call-expr")
    return ExpressionKind::Call;
  if (hasPrefix(fact, "variant-value:"))
    return ExpressionKind::VariantValue;
  if (hasPrefix(fact, "variant-literal:"))
    return ExpressionKind::VariantLiteral;
  if (hasPrefix(fact, "field:"))
    return ExpressionKind::Field;
  if (hasPrefix(fact, "index:"))
    return ExpressionKind::Index;
  if (fact == "tuple")
    return ExpressionKind::Tuple;
  if (fact == "unit")
    return ExpressionKind::Unit;
  if (fact == "paren")
    return ExpressionKind::Paren;
  if (fact == "block")
    return ExpressionKind::Block;
  if (fact == "closure" || hasPrefix(fact, "closure:"))
    return ExpressionKind::Closure;
  if (fact == "async-block")
    return ExpressionKind::AsyncBlock;
  if (fact == "trust-block")
    return ExpressionKind::TrustBlock;
  if (hasPrefix(fact, "await:"))
    return ExpressionKind::Await;
  if (hasPrefix(fact, "try:"))
    return ExpressionKind::Try;
  if (hasPrefix(fact, "return-expr:"))
    return ExpressionKind::Return;
  if (hasPrefix(fact, "range:"))
    return ExpressionKind::Range;
  if (hasPrefix(fact, "cast:"))
    return ExpressionKind::Cast;
  if (hasPrefix(fact, "prefix:"))
    return ExpressionKind::Prefix;
  if (hasPrefix(fact, "move:"))
    return ExpressionKind::Move;
  if (hasPrefix(fact, "mut:"))
    return ExpressionKind::Mut;
  if (fact == "if-expr")
    return ExpressionKind::If;
  if (fact == "while-expr")
    return ExpressionKind::While;
  if (fact == "for-expr")
    return ExpressionKind::For;
  if (fact == "match" || hasPrefix(fact, "match:"))
    return ExpressionKind::Match;
  if (hasPrefix(fact, "struct-literal:"))
    return ExpressionKind::StructLiteral;
  return ExpressionKind::Unknown;
}

std::string_view legacyExpressionKind(ExpressionKind kind) {
  switch (kind) {
  case ExpressionKind::Unknown:
    return "unknown";
  case ExpressionKind::Assignment:
    return "assignment";
  case ExpressionKind::Binary:
    return "binary";
  case ExpressionKind::Compare:
    return "compare";
  case ExpressionKind::Name:
    return "name";
  case ExpressionKind::LiteralInt:
    return "literal-int";
  case ExpressionKind::LiteralFloat:
    return "literal-float";
  case ExpressionKind::LiteralBool:
    return "literal-bool";
  case ExpressionKind::LiteralChar:
    return "literal-char";
  case ExpressionKind::LiteralString:
    return "literal-string";
  case ExpressionKind::Call:
    return "call";
  case ExpressionKind::MethodCall:
    return "method-call";
  case ExpressionKind::TypeStaticCall:
    return "type-static-call";
  case ExpressionKind::VariantValue:
    return "variant-value";
  case ExpressionKind::VariantLiteral:
    return "variant-literal";
  case ExpressionKind::Field:
    return "field-access";
  case ExpressionKind::Index:
    return "index";
  case ExpressionKind::Tuple:
    return "tuple";
  case ExpressionKind::Unit:
    return "unit";
  case ExpressionKind::Paren:
    return "paren";
  case ExpressionKind::Block:
    return "block";
  case ExpressionKind::Closure:
    return "closure";
  case ExpressionKind::AsyncBlock:
    return "async-block";
  case ExpressionKind::TrustBlock:
    return "trust-block";
  case ExpressionKind::Await:
    return "await";
  case ExpressionKind::Try:
    return "try";
  case ExpressionKind::Return:
    return "return";
  case ExpressionKind::Range:
    return "range";
  case ExpressionKind::Cast:
    return "cast";
  case ExpressionKind::Prefix:
    return "prefix";
  case ExpressionKind::Move:
    return "access-move";
  case ExpressionKind::Mut:
    return "access-mut";
  case ExpressionKind::If:
    return "if-expr";
  case ExpressionKind::While:
    return "while-expr";
  case ExpressionKind::For:
    return "for-expr";
  case ExpressionKind::Match:
    return "match";
  case ExpressionKind::StructLiteral:
    return "struct-literal";
  }
  return "unknown";
}

std::string legacyExpressionKind(const ExpressionNode &node) {
  if (node.kind == ExpressionKind::Match && hasPrefix(node.fact, "match:"))
    return node.fact;
  if (node.kind == ExpressionKind::Unknown && !node.fact.empty())
    return node.fact;
  return std::string(legacyExpressionKind(node.kind));
}

std::string_view legacyChildKind(const ExpressionChild &child) {
  return std::holds_alternative<ExpressionId>(child) ? "expr" : "body";
}

StatementKind classifyStatementKind(std::string_view kind) {
  if (hasPrefix(kind, "stmt."))
    kind.remove_prefix(std::string_view("stmt.").size());

  if (kind == "expr")
    return StatementKind::Expr;
  if (kind == "return")
    return StatementKind::Return;
  if (kind == "val" || kind == "pattern-val")
    return StatementKind::Val;
  if (kind == "var" || kind == "pattern-var")
    return StatementKind::Var;
  if (kind == "const")
    return StatementKind::Const;
  if (kind == "assign" || kind == "assignment")
    return StatementKind::Assignment;
  if (kind == "if")
    return StatementKind::If;
  if (kind == "if-pattern")
    return StatementKind::IfPattern;
  if (kind == "else")
    return StatementKind::Else;
  if (kind == "while")
    return StatementKind::While;
  if (kind == "while-pattern")
    return StatementKind::WhilePattern;
  if (kind == "for")
    return StatementKind::For;
  if (kind == "match")
    return StatementKind::Match;
  if (kind == "match-arm")
    return StatementKind::MatchArm;
  if (kind == "try")
    return StatementKind::Try;
  if (kind == "break")
    return StatementKind::Break;
  if (kind == "continue")
    return StatementKind::Continue;
  if (kind == "block")
    return StatementKind::Block;
  return StatementKind::Unknown;
}

std::string_view legacyStatementKind(StatementKind kind) {
  switch (kind) {
  case StatementKind::Unknown:
    return "unknown";
  case StatementKind::Expr:
    return "expr";
  case StatementKind::Return:
    return "return";
  case StatementKind::Val:
    return "val";
  case StatementKind::Var:
    return "var";
  case StatementKind::Const:
    return "const";
  case StatementKind::Assignment:
    return "assign";
  case StatementKind::If:
    return "if";
  case StatementKind::IfPattern:
    return "if-pattern";
  case StatementKind::Else:
    return "else";
  case StatementKind::While:
    return "while";
  case StatementKind::WhilePattern:
    return "while-pattern";
  case StatementKind::For:
    return "for";
  case StatementKind::Match:
    return "match";
  case StatementKind::MatchArm:
    return "match-arm";
  case StatementKind::Try:
    return "try";
  case StatementKind::Break:
    return "break";
  case StatementKind::Continue:
    return "continue";
  case StatementKind::Block:
    return "block";
  }
  return "unknown";
}

StatementBodyKind classifyStatementBodyKind(std::string_view kind) {
  if (hasPrefix(kind, "ast."))
    kind.remove_prefix(std::string_view("ast.").size());

  if (kind == "function" || kind == "function-body")
    return StatementBodyKind::Function;
  if (kind == "block" || kind == "block-body")
    return StatementBodyKind::Block;
  if (kind == "closure" || kind == "closure-body")
    return StatementBodyKind::Closure;
  if (kind == "async" || kind == "async-body")
    return StatementBodyKind::Async;
  if (kind == "trust" || kind == "trust-body")
    return StatementBodyKind::Trust;
  if (kind == "control" || kind == "control-body")
    return StatementBodyKind::Control;
  return StatementBodyKind::Unknown;
}

std::string_view legacyStatementBodyKind(StatementBodyKind kind) {
  switch (kind) {
  case StatementBodyKind::Unknown:
    return "unknown";
  case StatementBodyKind::Function:
    return "function";
  case StatementBodyKind::Block:
    return "block";
  case StatementBodyKind::Closure:
    return "closure";
  case StatementBodyKind::Async:
    return "async";
  case StatementBodyKind::Trust:
    return "trust";
  case StatementBodyKind::Control:
    return "control";
  }
  return "unknown";
}

DeclarationKind classifyDeclarationKind(std::string_view kind) {
  if (hasPrefix(kind, "decl."))
    kind.remove_prefix(std::string_view("decl.").size());
  if (kind == "module")
    return DeclarationKind::Module;
  if (kind == "import")
    return DeclarationKind::Import;
  if (kind == "const")
    return DeclarationKind::Const;
  if (kind == "static")
    return DeclarationKind::Static;
  if (kind == "enum")
    return DeclarationKind::Enum;
  if (kind == "struct")
    return DeclarationKind::Struct;
  if (kind == "interface")
    return DeclarationKind::Interface;
  if (kind == "impl")
    return DeclarationKind::Impl;
  if (kind == "function" || kind == "fn")
    return DeclarationKind::Function;
  if (kind == "type-alias" || kind == "type")
    return DeclarationKind::TypeAlias;
  if (kind == "extern" || kind == "extern-block")
    return DeclarationKind::Extern;
  if (kind == "enum-variant" || kind == "variant")
    return DeclarationKind::EnumVariant;
  if (kind == "enum-variant-payload" || kind == "variant-payload")
    return DeclarationKind::EnumVariantPayload;
  if (kind == "enum-variant-field" || kind == "variant-field")
    return DeclarationKind::EnumVariantField;
  if (kind == "struct-field")
    return DeclarationKind::StructField;
  if (kind == "interface-field")
    return DeclarationKind::InterfaceField;
  if (kind == "interface-method")
    return DeclarationKind::InterfaceMethod;
  if (kind == "impl-method")
    return DeclarationKind::ImplMethod;
  if (kind == "impl-const")
    return DeclarationKind::ImplConst;
  if (kind == "destroy")
    return DeclarationKind::Destroy;
  if (kind == "value-parameter" || kind == "value-param" || kind == "param")
    return DeclarationKind::ValueParameter;
  if (kind == "receiver-parameter" || kind == "receiver-param" ||
      kind == "receiver")
    return DeclarationKind::ReceiverParameter;
  if (kind == "type-generic-parameter" || kind == "type-generic-param" ||
      kind == "generic-param")
    return DeclarationKind::TypeGenericParameter;
  if (kind == "const-generic-parameter" || kind == "const-generic-param")
    return DeclarationKind::ConstGenericParameter;
  return DeclarationKind::Unknown;
}

std::string_view legacyDeclarationKind(DeclarationKind kind) {
  switch (kind) {
  case DeclarationKind::Unknown:
    return "unknown";
  case DeclarationKind::Module:
    return "module";
  case DeclarationKind::Import:
    return "import";
  case DeclarationKind::Const:
    return "const";
  case DeclarationKind::Static:
    return "static";
  case DeclarationKind::Enum:
    return "enum";
  case DeclarationKind::Struct:
    return "struct";
  case DeclarationKind::Interface:
    return "interface";
  case DeclarationKind::Impl:
    return "impl";
  case DeclarationKind::Function:
    return "function";
  case DeclarationKind::TypeAlias:
    return "type-alias";
  case DeclarationKind::Extern:
    return "extern";
  case DeclarationKind::EnumVariant:
    return "enum-variant";
  case DeclarationKind::EnumVariantPayload:
    return "enum-variant-payload";
  case DeclarationKind::EnumVariantField:
    return "enum-variant-field";
  case DeclarationKind::StructField:
    return "struct-field";
  case DeclarationKind::InterfaceField:
    return "interface-field";
  case DeclarationKind::InterfaceMethod:
    return "interface-method";
  case DeclarationKind::ImplMethod:
    return "impl-method";
  case DeclarationKind::ImplConst:
    return "impl-const";
  case DeclarationKind::Destroy:
    return "destroy";
  case DeclarationKind::ValueParameter:
    return "value-parameter";
  case DeclarationKind::ReceiverParameter:
    return "receiver-parameter";
  case DeclarationKind::TypeGenericParameter:
    return "type-generic-parameter";
  case DeclarationKind::ConstGenericParameter:
    return "const-generic-parameter";
  }
  return "unknown";
}

TypeKind classifyTypeKind(std::string_view kind) {
  if (hasPrefix(kind, "type."))
    kind.remove_prefix(std::string_view("type.").size());
  if (kind == "path")
    return TypeKind::Path;
  if (kind == "generic")
    return TypeKind::Generic;
  if (kind == "tuple")
    return TypeKind::Tuple;
  if (kind == "array")
    return TypeKind::Array;
  if (kind == "reference" || kind == "ref")
    return TypeKind::Reference;
  if (kind == "self")
    return TypeKind::Self;
  if (kind == "unit")
    return TypeKind::Unit;
  return TypeKind::Unknown;
}

std::string_view legacyTypeKind(TypeKind kind) {
  switch (kind) {
  case TypeKind::Unknown:
    return "unknown";
  case TypeKind::Path:
    return "path";
  case TypeKind::Generic:
    return "generic";
  case TypeKind::Tuple:
    return "tuple";
  case TypeKind::Array:
    return "array";
  case TypeKind::Reference:
    return "reference";
  case TypeKind::Self:
    return "self";
  case TypeKind::Unit:
    return "unit";
  }
  return "unknown";
}

PatternKind classifyPatternKind(std::string_view kind) {
  if (hasPrefix(kind, "pattern."))
    kind.remove_prefix(std::string_view("pattern.").size());
  if (kind == "wildcard")
    return PatternKind::Wildcard;
  if (kind == "binding")
    return PatternKind::Binding;
  if (kind == "literal")
    return PatternKind::Literal;
  if (kind == "tuple")
    return PatternKind::Tuple;
  if (kind == "struct")
    return PatternKind::Struct;
  if (kind == "variant")
    return PatternKind::Variant;
  if (kind == "range")
    return PatternKind::Range;
  if (kind == "or")
    return PatternKind::Or;
  return PatternKind::Unknown;
}

std::string_view legacyPatternKind(PatternKind kind) {
  switch (kind) {
  case PatternKind::Unknown:
    return "unknown";
  case PatternKind::Wildcard:
    return "wildcard";
  case PatternKind::Binding:
    return "binding";
  case PatternKind::Literal:
    return "literal";
  case PatternKind::Tuple:
    return "tuple";
  case PatternKind::Struct:
    return "struct";
  case PatternKind::Variant:
    return "variant";
  case PatternKind::Range:
    return "range";
  case PatternKind::Or:
    return "or";
  }
  return "unknown";
}

std::string_view legacySourceKind(SourceKind kind) {
  switch (kind) {
  case SourceKind::AccessExpression:
    return "access-expr";
  case SourceKind::Attribute:
    return "attribute";
  case SourceKind::AttributeArgument:
    return "attribute-arg";
  case SourceKind::Block:
    return "block";
  case SourceKind::CastExpression:
    return "cast-expr";
  case SourceKind::ClosureParameter:
    return "closure-param";
  case SourceKind::File:
    return "file";
  case SourceKind::GenericArgument:
    return "generic-arg";
  case SourceKind::ImportItem:
    return "import-item";
  case SourceKind::ImportPath:
    return "import-path";
  case SourceKind::InterfaceParent:
    return "interface-parent";
  case SourceKind::PathSegment:
    return "path-segment";
  case SourceKind::PatternAlternative:
    return "pattern-alt";
  case SourceKind::PatternAtom:
    return "pattern-atom";
  case SourceKind::PatternBound:
    return "pattern-bound";
  case SourceKind::PatternCondition:
    return "pattern-condition";
  case SourceKind::PatternElement:
    return "pattern-element";
  case SourceKind::PatternField:
    return "pattern-field";
  case SourceKind::ReturnExpression:
    return "return-expr";
  case SourceKind::Statement:
    return "stmt";
  case SourceKind::TypeComponent:
    return "type-component";
  }
  return "unknown";
}

std::string_view expressionOperatorName(ExpressionOperator operation) {
  switch (operation) {
  case ExpressionOperator::Unknown: return "unknown";
  case ExpressionOperator::Assign: return "assign";
  case ExpressionOperator::AddAssign: return "add-assign";
  case ExpressionOperator::SubtractAssign: return "subtract-assign";
  case ExpressionOperator::MultiplyAssign: return "multiply-assign";
  case ExpressionOperator::DivideAssign: return "divide-assign";
  case ExpressionOperator::RemainderAssign: return "remainder-assign";
  case ExpressionOperator::BitAndAssign: return "bit-and-assign";
  case ExpressionOperator::BitOrAssign: return "bit-or-assign";
  case ExpressionOperator::BitXorAssign: return "bit-xor-assign";
  case ExpressionOperator::ShiftLeftAssign: return "shift-left-assign";
  case ExpressionOperator::ShiftRightAssign: return "shift-right-assign";
  case ExpressionOperator::Add: return "add";
  case ExpressionOperator::Subtract: return "subtract";
  case ExpressionOperator::Multiply: return "multiply";
  case ExpressionOperator::Divide: return "divide";
  case ExpressionOperator::Remainder: return "remainder";
  case ExpressionOperator::Equal: return "equal";
  case ExpressionOperator::NotEqual: return "not-equal";
  case ExpressionOperator::Less: return "less";
  case ExpressionOperator::LessEqual: return "less-equal";
  case ExpressionOperator::Greater: return "greater";
  case ExpressionOperator::GreaterEqual: return "greater-equal";
  case ExpressionOperator::LogicalAnd: return "logical-and";
  case ExpressionOperator::LogicalOr: return "logical-or";
  case ExpressionOperator::BitAnd: return "bit-and";
  case ExpressionOperator::BitOr: return "bit-or";
  case ExpressionOperator::BitXor: return "bit-xor";
  case ExpressionOperator::ShiftLeft: return "shift-left";
  case ExpressionOperator::ShiftRight: return "shift-right";
  case ExpressionOperator::Negate: return "negate";
  case ExpressionOperator::LogicalNot: return "logical-not";
  case ExpressionOperator::BitNot: return "bit-not";
  case ExpressionOperator::RangeExclusive: return "range-exclusive";
  case ExpressionOperator::RangeInclusive: return "range-inclusive";
  }
  return "unknown";
}

std::string_view childRoleName(AstChildRoleKind role) {
  switch (role) {
  case AstChildRoleKind::Unknown: return "unknown";
  case AstChildRoleKind::Operand: return "operand";
  case AstChildRoleKind::Left: return "left";
  case AstChildRoleKind::Right: return "right";
  case AstChildRoleKind::Target: return "target";
  case AstChildRoleKind::Value: return "value";
  case AstChildRoleKind::Callee: return "callee";
  case AstChildRoleKind::Receiver: return "receiver";
  case AstChildRoleKind::Argument: return "argument";
  case AstChildRoleKind::Base: return "base";
  case AstChildRoleKind::Index: return "index";
  case AstChildRoleKind::Element: return "element";
  case AstChildRoleKind::Field: return "field";
  case AstChildRoleKind::Condition: return "condition";
  case AstChildRoleKind::Scrutinee: return "scrutinee";
  case AstChildRoleKind::Iterable: return "iterable";
  case AstChildRoleKind::Then: return "then";
  case AstChildRoleKind::Else: return "else";
  case AstChildRoleKind::Body: return "body";
  case AstChildRoleKind::Guard: return "guard";
  case AstChildRoleKind::Arm: return "arm";
  case AstChildRoleKind::Pattern: return "pattern";
  case AstChildRoleKind::LowerBound: return "lower-bound";
  case AstChildRoleKind::UpperBound: return "upper-bound";
  case AstChildRoleKind::TypeArgument: return "type-argument";
  case AstChildRoleKind::Bound: return "bound";
  case AstChildRoleKind::Referent: return "referent";
  case AstChildRoleKind::Payload: return "payload";
  case AstChildRoleKind::Alternative: return "alternative";
  }
  return "unknown";
}

void appendExpressionGraph(ExpressionGraph &graph, ExpressionNode node) {
  graph.nodes.push_back(std::move(node));
}

void appendExpressionGraph(ExpressionGraph &graph, ExpressionBodyNode node) {
  graph.bodyNodes.push_back(std::move(node));
}

void appendExpressionGraph(ExpressionGraph &graph, ExpressionEdge edge) {
  graph.edges.push_back(std::move(edge));
}

void appendExpressionGraph(ExpressionGraph &destination,
                           const ExpressionGraph &source) {
  destination.nodes.insert(destination.nodes.end(), source.nodes.begin(),
                           source.nodes.end());
  destination.bodyNodes.insert(destination.bodyNodes.end(),
                               source.bodyNodes.begin(),
                               source.bodyNodes.end());
  destination.edges.insert(destination.edges.end(), source.edges.begin(),
                           source.edges.end());
}

void appendExpressionGraph(ExpressionGraph &destination,
                           ExpressionGraph &&source) {
  destination.nodes.insert(destination.nodes.end(),
                           std::make_move_iterator(source.nodes.begin()),
                           std::make_move_iterator(source.nodes.end()));
  destination.bodyNodes.insert(
      destination.bodyNodes.end(),
      std::make_move_iterator(source.bodyNodes.begin()),
      std::make_move_iterator(source.bodyNodes.end()));
  destination.edges.insert(destination.edges.end(),
                           std::make_move_iterator(source.edges.begin()),
                           std::make_move_iterator(source.edges.end()));
}

void appendStatementGraph(StatementGraph &graph, StatementNode node) {
  graph.nodes.push_back(std::move(node));
}

void appendStatementGraph(StatementGraph &graph, StatementBodyNode node) {
  graph.bodyNodes.push_back(std::move(node));
}

void appendStatementGraph(StatementGraph &graph, StatementEdge edge) {
  graph.edges.push_back(std::move(edge));
}

void appendStatementGraph(StatementGraph &graph,
                          StatementExpressionEdge edge) {
  graph.expressionEdges.push_back(std::move(edge));
}

void appendStatementGraph(StatementGraph &graph, StatementBodyEdge edge) {
  graph.bodyEdges.push_back(std::move(edge));
}

void appendStatementGraph(StatementGraph &destination,
                          const StatementGraph &source) {
  destination.nodes.insert(destination.nodes.end(), source.nodes.begin(),
                           source.nodes.end());
  destination.bodyNodes.insert(destination.bodyNodes.end(),
                               source.bodyNodes.begin(),
                               source.bodyNodes.end());
  destination.edges.insert(destination.edges.end(), source.edges.begin(),
                           source.edges.end());
  destination.expressionEdges.insert(destination.expressionEdges.end(),
                                     source.expressionEdges.begin(),
                                     source.expressionEdges.end());
  destination.bodyEdges.insert(destination.bodyEdges.end(),
                               source.bodyEdges.begin(), source.bodyEdges.end());
}

void appendStatementGraph(StatementGraph &destination,
                          StatementGraph &&source) {
  destination.nodes.insert(destination.nodes.end(),
                           std::make_move_iterator(source.nodes.begin()),
                           std::make_move_iterator(source.nodes.end()));
  destination.bodyNodes.insert(
      destination.bodyNodes.end(),
      std::make_move_iterator(source.bodyNodes.begin()),
      std::make_move_iterator(source.bodyNodes.end()));
  destination.edges.insert(destination.edges.end(),
                           std::make_move_iterator(source.edges.begin()),
                           std::make_move_iterator(source.edges.end()));
  destination.expressionEdges.insert(
      destination.expressionEdges.end(),
      std::make_move_iterator(source.expressionEdges.begin()),
      std::make_move_iterator(source.expressionEdges.end()));
  destination.bodyEdges.insert(destination.bodyEdges.end(),
                               std::make_move_iterator(source.bodyEdges.begin()),
                               std::make_move_iterator(source.bodyEdges.end()));
}

void appendDeclarationGraph(DeclarationGraph &graph, DeclarationNode node) {
  graph.nodes.push_back(std::move(node));
}

void appendDeclarationGraph(DeclarationGraph &graph, DeclarationEdge edge) {
  graph.edges.push_back(std::move(edge));
}

void appendDeclarationGraph(DeclarationGraph &graph,
                            DeclarationTypeEdge edge) {
  graph.typeEdges.push_back(std::move(edge));
}

void appendDeclarationGraph(DeclarationGraph &destination,
                            const DeclarationGraph &source) {
  destination.nodes.insert(destination.nodes.end(), source.nodes.begin(),
                           source.nodes.end());
  destination.edges.insert(destination.edges.end(), source.edges.begin(),
                           source.edges.end());
  destination.typeEdges.insert(destination.typeEdges.end(),
                               source.typeEdges.begin(), source.typeEdges.end());
}

void appendDeclarationGraph(DeclarationGraph &destination,
                            DeclarationGraph &&source) {
  destination.nodes.insert(destination.nodes.end(),
                           std::make_move_iterator(source.nodes.begin()),
                           std::make_move_iterator(source.nodes.end()));
  destination.edges.insert(destination.edges.end(),
                           std::make_move_iterator(source.edges.begin()),
                           std::make_move_iterator(source.edges.end()));
  destination.typeEdges.insert(destination.typeEdges.end(),
                               std::make_move_iterator(source.typeEdges.begin()),
                               std::make_move_iterator(source.typeEdges.end()));
}

void appendTypeGraph(TypeGraph &graph, TypeNode node) {
  graph.nodes.push_back(std::move(node));
}

void appendTypeGraph(TypeGraph &graph, TypeEdge edge) {
  graph.edges.push_back(std::move(edge));
}

void appendTypeGraph(TypeGraph &destination, const TypeGraph &source) {
  destination.nodes.insert(destination.nodes.end(), source.nodes.begin(),
                           source.nodes.end());
  destination.edges.insert(destination.edges.end(), source.edges.begin(),
                           source.edges.end());
}

void appendTypeGraph(TypeGraph &destination, TypeGraph &&source) {
  destination.nodes.insert(destination.nodes.end(),
                           std::make_move_iterator(source.nodes.begin()),
                           std::make_move_iterator(source.nodes.end()));
  destination.edges.insert(destination.edges.end(),
                           std::make_move_iterator(source.edges.begin()),
                           std::make_move_iterator(source.edges.end()));
}

void appendPatternGraph(PatternGraph &graph, PatternNode node) {
  graph.nodes.push_back(std::move(node));
}

void appendPatternGraph(PatternGraph &graph, PatternEdge edge) {
  graph.edges.push_back(std::move(edge));
}

void appendPatternGraph(PatternGraph &destination, const PatternGraph &source) {
  destination.nodes.insert(destination.nodes.end(), source.nodes.begin(),
                           source.nodes.end());
  destination.edges.insert(destination.edges.end(), source.edges.begin(),
                           source.edges.end());
}

void appendPatternGraph(PatternGraph &destination, PatternGraph &&source) {
  destination.nodes.insert(destination.nodes.end(),
                           std::make_move_iterator(source.nodes.begin()),
                           std::make_move_iterator(source.nodes.end()));
  destination.edges.insert(destination.edges.end(),
                           std::make_move_iterator(source.edges.begin()),
                           std::make_move_iterator(source.edges.end()));
}

void appendControlGraph(ControlGraph &graph, ForControlRelation relation) {
  graph.forRelations.push_back(std::move(relation));
}

void appendControlGraph(ControlGraph &graph, MatchControlRelation relation) {
  graph.matchRelations.push_back(std::move(relation));
}

void appendControlGraph(ControlGraph &graph, MatchArmRelation relation) {
  graph.matchArms.push_back(std::move(relation));
}

void appendControlGraph(ControlGraph &destination, const ControlGraph &source) {
  destination.forRelations.insert(destination.forRelations.end(),
                                  source.forRelations.begin(),
                                  source.forRelations.end());
  destination.matchRelations.insert(destination.matchRelations.end(),
                                    source.matchRelations.begin(),
                                    source.matchRelations.end());
  destination.matchArms.insert(destination.matchArms.end(),
                               source.matchArms.begin(),
                               source.matchArms.end());
}

void appendControlGraph(ControlGraph &destination, ControlGraph &&source) {
  destination.forRelations.insert(
      destination.forRelations.end(),
      std::make_move_iterator(source.forRelations.begin()),
      std::make_move_iterator(source.forRelations.end()));
  destination.matchRelations.insert(
      destination.matchRelations.end(),
      std::make_move_iterator(source.matchRelations.begin()),
      std::make_move_iterator(source.matchRelations.end()));
  destination.matchArms.insert(
      destination.matchArms.end(),
      std::make_move_iterator(source.matchArms.begin()),
      std::make_move_iterator(source.matchArms.end()));
}

void appendSourceGraph(SourceGraph &graph, SourceNode node) {
  graph.nodes.push_back(std::move(node));
}

void appendSourceGraph(SourceGraph &graph, SourceEdge edge) {
  graph.edges.push_back(std::move(edge));
}

void appendSourceGraph(SourceGraph &destination, const SourceGraph &source) {
  destination.nodes.insert(destination.nodes.end(), source.nodes.begin(),
                           source.nodes.end());
  destination.edges.insert(destination.edges.end(), source.edges.begin(),
                           source.edges.end());
}

void appendSourceGraph(SourceGraph &destination, SourceGraph &&source) {
  destination.nodes.insert(destination.nodes.end(),
                           std::make_move_iterator(source.nodes.begin()),
                           std::make_move_iterator(source.nodes.end()));
  destination.edges.insert(destination.edges.end(),
                           std::make_move_iterator(source.edges.begin()),
                           std::make_move_iterator(source.edges.end()));
}

ExpressionGraphVerification
verifyExpressionGraph(const ExpressionGraph &graph) {
  std::set<ScopedId> expressionKeys;
  std::set<ScopedId> bodyKeys;
  std::set<ScopedId> assignmentKeys;
  std::map<ScopedId, std::size_t> idCounts;

  for (const auto &node : graph.nodes) {
    const ScopedId key = scopedId(node.origin, node.id.value);
    expressionKeys.insert(key);
    ++idCounts[key];
    if (node.kind == ExpressionKind::Assignment)
      assignmentKeys.insert(key);
  }
  for (const auto &node : graph.bodyNodes) {
    const ScopedId key = scopedId(node.origin, node.id.value);
    bodyKeys.insert(key);
    ++idCounts[key];
  }

  ExpressionGraphVerification verification;
  verification.expressionNodes = graph.nodes.size();
  verification.bodyNodes = graph.bodyNodes.size();
  verification.edges = graph.edges.size();
  verification.assignments = assignmentKeys.size();

  for (const auto &[key, count] : idCounts) {
    static_cast<void>(key);
    if (count > 1)
      verification.nodeIdCollisions += count - 1;
  }

  for (const auto &node : graph.bodyNodes) {
    if (!expressionKeys.contains(scopedId(node.origin, node.parent.value)))
      ++verification.danglingParents;
  }

  std::map<ScopedId, std::map<std::string, std::size_t>> assignmentRoles;
  for (const auto &edge : graph.edges) {
    const ScopedId parentKey = scopedId(edge.origin, edge.parent.value);
    if (!expressionKeys.contains(parentKey))
      ++verification.danglingParents;
    if (assignmentKeys.contains(parentKey))
      ++assignmentRoles[parentKey][edge.role];

    std::visit(
        [&](const auto &child) {
          const ScopedId childKey = scopedId(edge.origin, child.value);
          using Child = std::decay_t<decltype(child)>;
          const bool found = std::is_same_v<Child, ExpressionId>
                                 ? expressionKeys.contains(childKey)
                                 : bodyKeys.contains(childKey);
          if (!found)
            ++verification.danglingChildren;
        },
        edge.child);
  }

  for (const auto &assignmentKey : assignmentKeys) {
    const auto found = assignmentRoles.find(assignmentKey);
    if (found == assignmentRoles.end()) {
      ++verification.malformedAssignments;
      continue;
    }

    const auto &roles = found->second;
    const auto target = roles.find("target");
    const auto value = roles.find("value");
    const std::size_t targetCount = target == roles.end() ? 0 : target->second;
    const std::size_t valueCount = value == roles.end() ? 0 : value->second;
    const std::size_t expectedEdges = targetCount + valueCount;
    std::size_t totalEdges = 0;
    for (const auto &[role, count] : roles) {
      static_cast<void>(role);
      totalEdges += count;
    }
    if (targetCount != 1 || valueCount != 1 || totalEdges != expectedEdges) {
      ++verification.malformedAssignments;
    }
  }

  return verification;
}

StatementGraphVerification verifyStatementGraph(const StatementGraph &graph) {
  std::set<ScopedId> bodyKeys;
  std::map<ScopedId, std::size_t> idCounts;
  std::map<ScopedId, std::size_t> statementIndexes;

  for (const auto &node : graph.nodes) {
    const ScopedId key = scopedId(node.origin, node.id.value);
    ++idCounts[key];
    statementIndexes.try_emplace(key, node.index);
  }
  for (const auto &node : graph.bodyNodes) {
    const ScopedId key = scopedId(node.origin, node.id.value);
    bodyKeys.insert(key);
    ++idCounts[key];
  }

  StatementGraphVerification verification;
  verification.statementNodes = graph.nodes.size();
  verification.bodyNodes = graph.bodyNodes.size();
  verification.edges = graph.edges.size();

  for (const auto &[key, count] : idCounts) {
    static_cast<void>(key);
    if (count > 1)
      verification.nodeIdCollisions += count - 1;
  }

  std::map<ScopedId, std::map<std::size_t, std::size_t>> bodyIndexes;
  for (const auto &edge : graph.edges) {
    const ScopedId parentKey = scopedId(edge.origin, edge.parent.value);
    const ScopedId childKey = scopedId(edge.origin, edge.child.value);
    const bool parentFound = bodyKeys.contains(parentKey);
    const auto child = statementIndexes.find(childKey);

    if (!parentFound)
      ++verification.danglingParents;
    if (child == statementIndexes.end())
      ++verification.danglingChildren;
    if (parentFound && child != statementIndexes.end())
      ++bodyIndexes[parentKey][child->second];
  }

  for (const auto &[bodyKey, indexes] : bodyIndexes) {
    static_cast<void>(bodyKey);
    for (const auto &[index, count] : indexes) {
      static_cast<void>(index);
      if (count > 1)
        verification.duplicateStatementIndexes += count - 1;
    }
  }

  return verification;
}

DeclarationGraphVerification
verifyDeclarationGraph(const DeclarationGraph &graph) {
  std::set<ScopedId> nodeKeys;
  std::map<ScopedId, std::size_t> idCounts;
  for (const auto &node : graph.nodes) {
    const ScopedId key = scopedId(node.origin, node.id.value);
    nodeKeys.insert(key);
    ++idCounts[key];
  }

  DeclarationGraphVerification verification;
  verification.declarationNodes = graph.nodes.size();
  verification.edges = graph.edges.size();

  for (const auto &[key, count] : idCounts) {
    static_cast<void>(key);
    if (count > 1)
      verification.nodeIdCollisions += count - 1;
  }
  for (const auto &node : graph.nodes) {
    if (node.id.value.empty() || node.kind == DeclarationKind::Unknown ||
        node.name.empty()) {
      ++verification.malformedNodes;
    }
  }

  std::map<ScopedId,
           std::map<std::string, std::map<std::size_t, std::size_t>>>
      childIndexes;
  for (const auto &edge : graph.edges) {
    const ScopedId parentKey = scopedId(edge.origin, edge.parent.value);
    const ScopedId childKey = scopedId(edge.origin, edge.child.value);
    if (!nodeKeys.contains(parentKey))
      ++verification.danglingParents;
    if (!nodeKeys.contains(childKey))
      ++verification.danglingChildren;
    if (nodeKeys.contains(parentKey))
      ++childIndexes[parentKey][edge.role][edge.index];
  }
  for (const auto &[parent, roles] : childIndexes) {
    static_cast<void>(parent);
    for (const auto &[role, indexes] : roles) {
      static_cast<void>(role);
      for (const auto &[index, count] : indexes) {
        static_cast<void>(index);
        if (count > 1)
          verification.duplicateChildIndexes += count - 1;
      }
    }
  }
  return verification;
}

TypeGraphVerification verifyTypeGraph(const TypeGraph &graph) {
  std::set<ScopedId> nodeKeys;
  std::map<ScopedId, std::size_t> idCounts;
  for (const auto &node : graph.nodes) {
    const ScopedId key = scopedId(node.origin, node.id.value);
    nodeKeys.insert(key);
    ++idCounts[key];
  }

  TypeGraphVerification verification;
  verification.typeNodes = graph.nodes.size();
  verification.edges = graph.edges.size();
  for (const auto &[key, count] : idCounts) {
    static_cast<void>(key);
    if (count > 1)
      verification.nodeIdCollisions += count - 1;
  }

  std::map<ScopedId, std::vector<const TypeEdge *>> outgoing;
  std::map<ScopedId,
           std::map<std::string, std::map<std::size_t, std::size_t>>>
      childIndexes;
  for (const auto &edge : graph.edges) {
    const ScopedId parentKey = scopedId(edge.origin, edge.parent.value);
    const ScopedId childKey = scopedId(edge.origin, edge.child.value);
    if (!nodeKeys.contains(parentKey))
      ++verification.danglingParents;
    if (!nodeKeys.contains(childKey))
      ++verification.danglingChildren;
    if (nodeKeys.contains(parentKey)) {
      outgoing[parentKey].push_back(&edge);
      ++childIndexes[parentKey][edge.role][edge.index];
    }
  }
  for (const auto &[parent, roles] : childIndexes) {
    static_cast<void>(parent);
    for (const auto &[role, indexes] : roles) {
      static_cast<void>(role);
      for (const auto &[index, count] : indexes) {
        static_cast<void>(index);
        if (count > 1)
          verification.duplicateChildIndexes += count - 1;
      }
    }
  }

  for (const auto &node : graph.nodes) {
    const ScopedId key = scopedId(node.origin, node.id.value);
    const auto found = outgoing.find(key);
    const std::vector<const TypeEdge *> empty;
    const auto &edges = found == outgoing.end() ? empty : found->second;
    bool malformed = node.id.value.empty() || node.kind == TypeKind::Unknown;
    const auto rolesAre = [&](std::string_view role) {
      for (const auto *edge : edges) {
        if (edge->role != role)
          return false;
      }
      return true;
    };

    switch (node.kind) {
    case TypeKind::Unknown:
      break;
    case TypeKind::Path:
      malformed = malformed || node.name.empty() || node.arrayLength.has_value() ||
                  node.mutableReference || !rolesAre("argument");
      break;
    case TypeKind::Generic:
      malformed = malformed || node.name.empty() || node.arrayLength.has_value() ||
                  node.mutableReference || !rolesAre("bound");
      break;
    case TypeKind::Tuple:
      malformed = malformed || !node.name.empty() || node.arrayLength.has_value() ||
                  node.mutableReference || !rolesAre("element");
      break;
    case TypeKind::Array:
      malformed = malformed || !node.name.empty() ||
                  !node.arrayLength.has_value() || node.mutableReference ||
                  edges.size() != 1 || !rolesAre("element");
      break;
    case TypeKind::Reference:
      malformed = malformed || !node.name.empty() || node.arrayLength.has_value() ||
                  edges.size() != 1 || !rolesAre("referent");
      break;
    case TypeKind::Self:
    case TypeKind::Unit:
      malformed = malformed || !node.name.empty() || node.arrayLength.has_value() ||
                  node.mutableReference || !edges.empty();
      break;
    }
    if (malformed)
      ++verification.malformedNodes;
  }
  return verification;
}

PatternGraphVerification verifyPatternGraph(const PatternGraph &graph) {
  std::set<ScopedId> nodeKeys;
  std::map<ScopedId, std::size_t> idCounts;
  for (const auto &node : graph.nodes) {
    const ScopedId key = scopedId(node.origin, node.id.value);
    nodeKeys.insert(key);
    ++idCounts[key];
  }

  PatternGraphVerification verification;
  verification.patternNodes = graph.nodes.size();
  verification.edges = graph.edges.size();
  for (const auto &[key, count] : idCounts) {
    static_cast<void>(key);
    if (count > 1)
      verification.nodeIdCollisions += count - 1;
  }

  std::map<ScopedId, std::vector<const PatternEdge *>> outgoing;
  std::map<ScopedId,
           std::map<std::string, std::map<std::size_t, std::size_t>>>
      childIndexes;
  for (const auto &edge : graph.edges) {
    const ScopedId parentKey = scopedId(edge.origin, edge.parent.value);
    const ScopedId childKey = scopedId(edge.origin, edge.child.value);
    if (!nodeKeys.contains(parentKey))
      ++verification.danglingParents;
    if (!nodeKeys.contains(childKey))
      ++verification.danglingChildren;
    if (nodeKeys.contains(parentKey)) {
      outgoing[parentKey].push_back(&edge);
      ++childIndexes[parentKey][edge.role][edge.index];
    }
  }
  for (const auto &[parent, roles] : childIndexes) {
    static_cast<void>(parent);
    for (const auto &[role, indexes] : roles) {
      static_cast<void>(role);
      for (const auto &[index, count] : indexes) {
        static_cast<void>(index);
        if (count > 1)
          verification.duplicateChildIndexes += count - 1;
      }
    }
  }

  for (const auto &node : graph.nodes) {
    const ScopedId key = scopedId(node.origin, node.id.value);
    const auto found = outgoing.find(key);
    const std::vector<const PatternEdge *> empty;
    const auto &edges = found == outgoing.end() ? empty : found->second;
    bool malformed = node.id.value.empty() || node.kind == PatternKind::Unknown;
    const auto rolesAre = [&](std::string_view role) {
      for (const auto *edge : edges) {
        if (edge->role != role)
          return false;
      }
      return true;
    };
    const bool hasRangePayload = !node.literal.empty() || !node.rangeEnd.empty() ||
                                 node.inclusiveRange;

    switch (node.kind) {
    case PatternKind::Unknown:
      break;
    case PatternKind::Wildcard:
      malformed = malformed || !node.name.empty() || hasRangePayload ||
                  !edges.empty();
      break;
    case PatternKind::Binding:
      malformed = malformed || node.name.empty() || hasRangePayload ||
                  !edges.empty();
      break;
    case PatternKind::Literal:
      malformed = malformed || !node.name.empty() || node.literal.empty() ||
                  !node.rangeEnd.empty() || node.inclusiveRange || !edges.empty();
      break;
    case PatternKind::Tuple:
      malformed = malformed || !node.name.empty() || hasRangePayload ||
                  !rolesAre("element");
      break;
    case PatternKind::Struct:
      malformed = malformed || node.name.empty() || hasRangePayload ||
                  !rolesAre("field");
      break;
    case PatternKind::Variant:
      malformed = malformed || node.name.empty() || hasRangePayload ||
                  !rolesAre("payload");
      break;
    case PatternKind::Range:
      malformed = malformed || !node.name.empty() || node.literal.empty() ||
                  node.rangeEnd.empty() || !edges.empty();
      break;
    case PatternKind::Or:
      malformed = malformed || !node.name.empty() || hasRangePayload ||
                  edges.size() < 2 || !rolesAre("alternative");
      break;
    }
    if (malformed)
      ++verification.malformedNodes;
  }
  return verification;
}

ControlGraphVerification
verifyControlGraph(const ControlGraph &graph,
                   const ExpressionGraph &expressions,
                   const StatementGraph &statements,
                   const PatternGraph &patterns) {
  std::set<ScopedId> expressionKeys;
  std::set<ScopedId> expressionBodyKeys;
  std::set<ScopedId> statementKeys;
  std::set<ScopedId> statementBodyKeys;
  std::set<CrossGraphId> referencedExpressionKeys;
  std::set<CrossGraphId> patternKeys;
  for (const auto &node : expressions.nodes) {
    expressionKeys.insert(scopedId(node.origin, node.id.value));
    referencedExpressionKeys.insert(crossGraphId(node.origin, node.id.value));
  }
  for (const auto &node : expressions.bodyNodes)
    expressionBodyKeys.insert(scopedId(node.origin, node.id.value));
  for (const auto &node : statements.nodes)
    statementKeys.insert(scopedId(node.origin, node.id.value));
  for (const auto &node : statements.bodyNodes)
    statementBodyKeys.insert(scopedId(node.origin, node.id.value));
  for (const auto &node : patterns.nodes)
    patternKeys.insert(crossGraphId(node.origin, node.id.value));

  const auto controlExists = [&](const AstOrigin &origin,
                                 const ControlId &control) {
    return std::visit(
        [&](const auto &id) {
          using Id = std::decay_t<decltype(id)>;
          const ScopedId key = scopedId(origin, id.value);
          if constexpr (std::is_same_v<Id, ExpressionId>)
            return expressionKeys.contains(key);
          return statementKeys.contains(key);
        },
        control);
  };
  const auto bodyExists = [&](const AstOrigin &origin,
                              const ControlBodyId &body) {
    return std::visit(
        [&](const auto &id) {
          using Id = std::decay_t<decltype(id)>;
          if constexpr (std::is_same_v<Id, ExpressionId>) {
            return referencedExpressionKeys.contains(
                crossGraphId(origin, id.value));
          } else if constexpr (std::is_same_v<Id, ExpressionBodyId>) {
            return expressionBodyKeys.contains(scopedId(origin, id.value));
          } else {
            return statementBodyKeys.contains(scopedId(origin, id.value));
          }
        },
        body);
  };
  const auto expressionExists = [&](const AstOrigin &origin,
                                    const ExpressionId &expression) {
    return referencedExpressionKeys.contains(
        crossGraphId(origin, expression.value));
  };
  const auto patternExists = [&](const AstOrigin &origin,
                                 const PatternId &pattern) {
    return patternKeys.contains(crossGraphId(origin, pattern.value));
  };

  ControlGraphVerification verification;
  verification.forRelations = graph.forRelations.size();
  verification.matchRelations = graph.matchRelations.size();
  verification.matchArms = graph.matchArms.size();

  std::map<ControlKey, std::size_t> forControls;
  std::map<ControlKey, std::size_t> matchControls;
  std::map<ScopedId, std::size_t> armIds;
  std::map<ControlKey, std::map<std::size_t, std::size_t>> armIndexes;
  std::set<ControlKey> expectedForControls;
  std::set<ControlKey> expectedMatchControls;
  std::map<ControlKey, std::set<std::size_t>> expectedExpressionArmIndexes;
  std::map<ControlKey, std::set<std::size_t>> expectedStatementArmIndexes;
  for (const auto &node : expressions.nodes) {
    const ControlId id = node.id;
    if (node.kind == ExpressionKind::For) {
      const auto iterable = std::find_if(
          expressions.edges.begin(), expressions.edges.end(),
          [&](const auto &edge) {
            return edge.origin.owner == node.origin.owner &&
                   edge.parent == node.id &&
                   edge.childRole.kind == AstChildRoleKind::Iterable;
          });
      const auto *iterableId =
          iterable == expressions.edges.end()
              ? nullptr
              : std::get_if<ExpressionId>(&iterable->child);
      const bool coveredByStatement =
          std::any_of(graph.forRelations.begin(), graph.forRelations.end(),
                      [&](const auto &relation) {
                        return std::holds_alternative<StatementId>(
                                   relation.iterator) &&
                               relation.origin.file == node.origin.file &&
                               relation.origin.module == node.origin.module &&
                               relation.origin.owner == node.origin.owner &&
                               relation.origin.line == node.origin.line &&
                               (iterableId == nullptr ||
                                relation.iterable == *iterableId);
                      });
      if (!coveredByStatement)
        expectedForControls.insert(controlKey(node.origin, id));
    }
    if (node.kind == ExpressionKind::Match)
      expectedMatchControls.insert(controlKey(node.origin, id));
  }
  for (const auto &node : statements.nodes) {
    const ControlId id = node.id;
    if (node.kind == StatementKind::For) {
      const bool coveredByExpression =
          node.expression.has_value() &&
          std::any_of(graph.forRelations.begin(), graph.forRelations.end(),
                      [&](const auto &relation) {
                        return std::holds_alternative<ExpressionId>(
                                   relation.iterator) &&
                               relation.origin.file == node.origin.file &&
                               relation.origin.module == node.origin.module &&
                               relation.origin.owner == node.origin.owner &&
                               relation.origin.line == node.origin.line &&
                               relation.iterable == *node.expression;
                      });
      if (!coveredByExpression)
        expectedForControls.insert(controlKey(node.origin, id));
    }
    if (node.kind == StatementKind::Match)
      expectedMatchControls.insert(controlKey(node.origin, id));
    if (node.kind != StatementKind::Match)
      continue;
    const ControlKey parent = controlKey(node.origin, ControlId{node.id});
    for (const auto &bodyEdge : statements.bodyEdges) {
      if (bodyEdge.origin.owner != node.origin.owner ||
          bodyEdge.parent != node.id || bodyEdge.role != "match")
        continue;
      for (const auto &statementEdge : statements.edges) {
        if (statementEdge.origin.owner != node.origin.owner ||
            statementEdge.parent != bodyEdge.child)
          continue;
        const auto arm = std::find_if(
            statements.nodes.begin(), statements.nodes.end(),
            [&](const auto &candidate) {
              return candidate.origin.owner == node.origin.owner &&
                     candidate.id == statementEdge.child &&
                     candidate.kind == StatementKind::MatchArm;
            });
        if (arm != statements.nodes.end())
          expectedStatementArmIndexes[parent].insert(arm->index);
      }
    }
  }
  for (const auto &edge : expressions.edges) {
    if (edge.childRole.kind != AstChildRoleKind::Arm ||
        !edge.childRole.index.has_value())
      continue;
    expectedExpressionArmIndexes[controlKey(
        edge.origin, ControlId{edge.parent})]
        .insert(*edge.childRole.index);
  }

  for (const auto &relation : graph.forRelations) {
    const ControlKey key = controlKey(relation.origin, relation.iterator);
    if (++forControls[key] > 1) ++verification.duplicateForControls;
    if (!controlExists(relation.origin, relation.iterator))
      ++verification.danglingControls;
    if (!expressionExists(relation.origin, relation.iterable))
      ++verification.danglingExpressions;
    if (!patternExists(relation.origin, relation.pattern))
      ++verification.danglingPatterns;
    if (!bodyExists(relation.origin, relation.body))
      ++verification.danglingBodies;
    if (relation.iterableRole.kind != AstChildRoleKind::Iterable ||
        relation.iterableRole.index.has_value() ||
        relation.patternRole.kind != AstChildRoleKind::Pattern ||
        relation.patternRole.index.has_value() ||
        relation.bodyRole.kind != AstChildRoleKind::Body ||
        relation.bodyRole.index.has_value()) {
      ++verification.malformedRelations;
    }
  }

  for (const auto &relation : graph.matchRelations) {
    const ControlKey key = controlKey(relation.origin, relation.match);
    if (++matchControls[key] > 1) ++verification.duplicateMatchControls;
    if (!controlExists(relation.origin, relation.match))
      ++verification.danglingControls;
    if (!expressionExists(relation.origin, relation.scrutinee))
      ++verification.danglingExpressions;
    if (relation.scrutineeRole.kind != AstChildRoleKind::Scrutinee ||
        relation.scrutineeRole.index.has_value()) {
      ++verification.malformedRelations;
    }
  }

  for (const auto &arm : graph.matchArms) {
    const ScopedId armKey = scopedId(arm.origin, arm.id.value);
    if (++armIds[armKey] > 1) ++verification.duplicateMatchArmIds;
    const ControlKey parentKey = controlKey(arm.origin, arm.match);
    if (!matchControls.contains(parentKey))
      ++verification.danglingMatchParents;
    if (++armIndexes[parentKey][arm.index] > 1)
      ++verification.duplicateMatchArmIndexes;
    if (!patternExists(arm.origin, arm.pattern))
      ++verification.danglingPatterns;
    if (arm.guard.has_value() &&
        !expressionExists(arm.origin, *arm.guard))
      ++verification.danglingExpressions;
    if (!bodyExists(arm.origin, arm.body))
      ++verification.danglingBodies;
    if (arm.armRole.kind != AstChildRoleKind::Arm ||
        arm.armRole.index != std::optional<std::size_t>{arm.index} ||
        arm.patternRole.kind != AstChildRoleKind::Pattern ||
        arm.patternRole.index.has_value() ||
        arm.guardRole.kind != AstChildRoleKind::Guard ||
        arm.guardRole.index.has_value() ||
        arm.bodyRole.kind != AstChildRoleKind::Body ||
        arm.bodyRole.index.has_value()) {
      ++verification.malformedRelations;
    }
  }
  for (const auto &key : expectedForControls) {
    if (!forControls.contains(key)) ++verification.missingForRelations;
  }
  for (const auto &key : expectedMatchControls) {
    if (!matchControls.contains(key)) ++verification.missingMatchRelations;
  }
  for (const auto &[parent, indexes] : expectedExpressionArmIndexes) {
    for (const std::size_t index : indexes) {
      const auto found = armIndexes.find(parent);
      if (found == armIndexes.end() || !found->second.contains(index))
        ++verification.missingMatchArmRelations;
    }
  }
  for (const auto &[parent, indexes] : expectedStatementArmIndexes) {
    for (const std::size_t index : indexes) {
      const auto found = armIndexes.find(parent);
      if (found == armIndexes.end() || !found->second.contains(index))
        ++verification.missingMatchArmRelations;
    }
  }
  return verification;
}

SourceGraphVerification verifySourceGraph(const SourceGraph &graph) {
  std::set<ScopedId> nodeKeys;
  std::map<ScopedId, std::size_t> idCounts;
  for (const auto &node : graph.nodes) {
    const ScopedId key = scopedId(node.origin, node.id.value);
    nodeKeys.insert(key);
    ++idCounts[key];
  }

  SourceGraphVerification verification;
  verification.sourceNodes = graph.nodes.size();
  verification.edges = graph.edges.size();
  for (const auto &[key, count] : idCounts) {
    static_cast<void>(key);
    if (count > 1)
      verification.nodeIdCollisions += count - 1;
  }

  std::map<ScopedId,
           std::map<std::string, std::map<std::size_t, std::size_t>>>
      childIndexes;
  for (const auto &edge : graph.edges) {
    const ScopedId parentKey = scopedId(edge.origin, edge.parent.value);
    const ScopedId childKey = scopedId(edge.origin, edge.child.value);
    if (!nodeKeys.contains(parentKey))
      ++verification.danglingParents;
    if (!nodeKeys.contains(childKey))
      ++verification.danglingChildren;
    if (nodeKeys.contains(parentKey))
      ++childIndexes[parentKey][edge.role][edge.index];
  }
  for (const auto &[parent, roles] : childIndexes) {
    static_cast<void>(parent);
    for (const auto &[role, indexes] : roles) {
      static_cast<void>(role);
      for (const auto &[index, count] : indexes) {
        static_cast<void>(index);
        if (count > 1)
          verification.duplicateChildIndexes += count - 1;
      }
    }
  }
  return verification;
}

SourceGraphVerification verifySourceGraph(
    const SourceGraph &graph, const ExpressionGraph &expressions,
    const StatementGraph &statements, const DeclarationGraph &declarations,
    const TypeGraph &types, const PatternGraph &patterns) {
  SourceGraphVerification verification = verifySourceGraph(graph);
  std::set<CrossGraphId> expressionKeys;
  std::set<ScopedId> statementKeys;
  std::set<ScopedId> bodyKeys;
  std::set<ScopedId> declarationKeys;
  std::set<CrossGraphId> typeKeys;
  std::set<CrossGraphId> patternKeys;

  for (const auto &node : expressions.nodes)
    expressionKeys.insert(crossGraphId(node.origin, node.id.value));
  for (const auto &node : statements.nodes)
    statementKeys.insert(scopedId(node.origin, node.id.value));
  for (const auto &node : statements.bodyNodes)
    bodyKeys.insert(scopedId(node.origin, node.id.value));
  for (const auto &node : declarations.nodes)
    declarationKeys.insert(scopedId(node.origin, node.id.value));
  for (const auto &node : types.nodes)
    typeKeys.insert(crossGraphId(node.origin, node.id.value));
  for (const auto &node : patterns.nodes)
    patternKeys.insert(crossGraphId(node.origin, node.id.value));

  for (const auto &node : graph.nodes) {
    if (node.expression &&
        !expressionKeys.contains(
            crossGraphId(node.origin, node.expression->value)))
      ++verification.danglingExpressions;
    if (node.statement &&
        !statementKeys.contains(scopedId(node.origin, node.statement->value)))
      ++verification.danglingStatements;
    if (node.body &&
        !bodyKeys.contains(scopedId(node.origin, node.body->value)))
      ++verification.danglingBodies;
    if (node.declaration &&
        !declarationKeys.contains(
            scopedId(node.origin, node.declaration->value)))
      ++verification.danglingDeclarations;
    if (node.type &&
        !typeKeys.contains(crossGraphId(node.origin, node.type->value)))
      ++verification.danglingTypes;
    if (node.pattern &&
        !patternKeys.contains(crossGraphId(node.origin, node.pattern->value)))
      ++verification.danglingPatterns;
  }
  return verification;
}

namespace {

TypedAstGraphVerification verifyTypedAstGraphsImpl(
    const DeclarationGraph &declarations, const TypeGraph &types,
    const PatternGraph &patterns, const StatementGraph &statements,
    const ExpressionGraph *expressions, const ControlGraph *controls) {
  TypedAstGraphVerification verification;
  verification.declarations = verifyDeclarationGraph(declarations);
  verification.statements = verifyStatementGraph(statements);
  verification.expressions =
      verifyExpressionGraph(expressions == nullptr ? ExpressionGraph{}
                                                   : *expressions);
  verification.types = verifyTypeGraph(types);
  verification.patterns = verifyPatternGraph(patterns);
  if (controls != nullptr) {
    verification.controls = verifyControlGraph(
        *controls,
        expressions == nullptr ? ExpressionGraph{} : *expressions,
        statements, patterns);
  }

  std::set<ScopedId> declarationKeys;
  std::set<ScopedId> statementKeys;
  std::set<ScopedId> statementBodyKeys;
  std::set<CrossGraphId> typeKeys;
  std::set<CrossGraphId> patternKeys;
  std::set<CrossGraphId> expressionKeys;
  for (const auto &node : declarations.nodes)
    declarationKeys.insert(scopedId(node.origin, node.id.value));
  for (const auto &node : statements.nodes)
    statementKeys.insert(scopedId(node.origin, node.id.value));
  for (const auto &node : statements.bodyNodes)
    statementBodyKeys.insert(scopedId(node.origin, node.id.value));
  for (const auto &node : types.nodes)
    typeKeys.insert(crossGraphId(node.origin, node.id.value));
  for (const auto &node : patterns.nodes)
    patternKeys.insert(crossGraphId(node.origin, node.id.value));
  if (expressions != nullptr) {
    for (const auto &node : expressions->nodes)
      expressionKeys.insert(crossGraphId(node.origin, node.id.value));
  }

  for (const auto &node : declarations.nodes) {
    if (node.declaredType.has_value() &&
        !typeKeys.contains(crossGraphId(node.origin, node.declaredType->value))) {
      ++verification.danglingDeclarationTypes;
    }
    if (node.pattern.has_value() &&
        !patternKeys.contains(crossGraphId(node.origin, node.pattern->value))) {
      ++verification.danglingDeclarationPatterns;
    }
  }
  for (const auto &node : statements.nodes) {
    if (node.typeId.has_value() &&
        !typeKeys.contains(crossGraphId(node.origin, node.typeId->value))) {
      ++verification.danglingStatementTypes;
    }
    if (node.patternId.has_value() &&
        !patternKeys.contains(crossGraphId(node.origin, node.patternId->value))) {
      ++verification.danglingStatementPatterns;
    }
    if (expressions != nullptr && node.expression.has_value() &&
        !expressionKeys.contains(
            crossGraphId(node.origin, node.expression->value))) {
      ++verification.danglingStatementExpressions;
    }
  }

  for (const auto &edge : declarations.typeEdges) {
    const bool parentFound = declarationKeys.contains(
        scopedId(edge.origin, edge.parent.value));
    const bool childFound =
        typeKeys.contains(crossGraphId(edge.origin, edge.child.value));
    if (!parentFound || !childFound)
      ++verification.danglingDeclarationTypeEdges;
  }
  verification.duplicateDeclarationTypeRoleIndexes =
      duplicateRoleIndexes(declarations.typeEdges, declarationKeys);

  if (expressions != nullptr) {
    for (const auto &edge : statements.expressionEdges) {
      const bool parentFound =
          statementKeys.contains(scopedId(edge.origin, edge.parent.value));
      const bool childFound =
          expressionKeys.contains(crossGraphId(edge.origin, edge.child.value));
      if (!parentFound || !childFound)
        ++verification.danglingStatementExpressions;
    }
    verification.duplicateStatementExpressionRoleIndexes =
        duplicateRoleIndexes(statements.expressionEdges, statementKeys);
  }

  for (const auto &edge : statements.bodyEdges) {
    const bool parentFound =
        statementKeys.contains(scopedId(edge.origin, edge.parent.value));
    const bool childFound = statementBodyKeys.contains(
        scopedId(edge.origin, edge.child.value));
    if (!parentFound || !childFound)
      ++verification.danglingStatementBodies;
  }
  verification.duplicateStatementBodyRoleIndexes =
      duplicateRoleIndexes(statements.bodyEdges, statementKeys);
  return verification;
}

} // namespace

TypedAstGraphVerification
verifyTypedAstGraphs(const DeclarationGraph &declarations,
                     const TypeGraph &types, const PatternGraph &patterns) {
  return verifyTypedAstGraphsImpl(declarations, types, patterns,
                                  StatementGraph{}, nullptr, nullptr);
}

TypedAstGraphVerification
verifyTypedAstGraphs(const DeclarationGraph &declarations,
                     const TypeGraph &types, const PatternGraph &patterns,
                     const StatementGraph &statements) {
  return verifyTypedAstGraphsImpl(declarations, types, patterns, statements,
                                  nullptr, nullptr);
}

TypedAstGraphVerification
verifyTypedAstGraphs(const DeclarationGraph &declarations,
                     const TypeGraph &types, const PatternGraph &patterns,
                     const StatementGraph &statements,
                     const ExpressionGraph &expressions) {
  return verifyTypedAstGraphsImpl(declarations, types, patterns, statements,
                                  &expressions, nullptr);
}

TypedAstGraphVerification
verifyTypedAstGraphs(const DeclarationGraph &declarations,
                     const TypeGraph &types, const PatternGraph &patterns,
                     const StatementGraph &statements,
                     const ExpressionGraph &expressions,
                     const ControlGraph &controls) {
  return verifyTypedAstGraphsImpl(declarations, types, patterns, statements,
                                  &expressions, &controls);
}

} // namespace zeno::stage0
