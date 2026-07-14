#pragma once

#include "hir.h"
#include "typed_ast.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace zeno::stage0::semantic {

// LoweringContext deliberately has no API accepting ExpressionNode::fact or
// any other opaque semantic string. A producer must decode syntax into the
// typed HIR payloads before inserting a node.
class LoweringContext {
public:
  explicit LoweringContext(HirModule &module) : module_(module) {}

  void registerSource(std::string file, std::string source);

  [[nodiscard]] SourceSpan spanFor(const AstOrigin &origin,
                                   std::size_t byteLength) const;
  [[nodiscard]] SourceSpan spanFor(const AstOrigin &origin,
                                   std::uint32_t endLine,
                                   std::uint32_t endColumn) const;

  [[nodiscard]] HirDeclarationId addDeclaration(HirDeclaration declaration);
  [[nodiscard]] HirTypeId addType(HirType type);
  [[nodiscard]] HirPatternId addPattern(HirPattern pattern);
  [[nodiscard]] HirExpressionId addExpression(HirExpression expression);
  [[nodiscard]] HirBodyId addBody(HirBody body);
  [[nodiscard]] HirFunctionId addFunction(HirFunction function);

  void bind(const DeclarationId &source, HirDeclarationId target);
  void bind(const TypeId &source, HirTypeId target);
  void bind(const PatternId &source, HirPatternId target);
  void bind(const ExpressionId &source, HirExpressionId target);
  void bind(const ExpressionBodyId &source, HirBodyId target);

  [[nodiscard]] std::optional<HirDeclarationId>
  lookup(const DeclarationId &source) const;
  [[nodiscard]] std::optional<HirTypeId> lookup(const TypeId &source) const;
  [[nodiscard]] std::optional<HirPatternId>
  lookup(const PatternId &source) const;
  [[nodiscard]] std::optional<HirExpressionId>
  lookup(const ExpressionId &source) const;
  [[nodiscard]] std::optional<HirBodyId>
  lookup(const ExpressionBodyId &source) const;

private:
  template <typename Id>
  static void bindId(std::unordered_map<std::string, Id> &map,
                     std::string_view source, Id target);

  HirModule &module_;
  std::unordered_map<std::string, std::string> sources_;
  std::unordered_map<std::string, HirDeclarationId> declarations_;
  std::unordered_map<std::string, HirTypeId> types_;
  std::unordered_map<std::string, HirPatternId> patterns_;
  std::unordered_map<std::string, HirExpressionId> expressions_;
  std::unordered_map<std::string, HirBodyId> bodies_;
};

} // namespace zeno::stage0::semantic
