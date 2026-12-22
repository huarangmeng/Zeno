#include "parser.h"

#include "lexer.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace zeno::stage0::frontend {
namespace {

template <typename T> ExprPtr makeExpr(SourceSpan span, T node) {
  auto expr = std::make_unique<Expr>();
  expr->span = std::move(span);
  expr->node = std::move(node);
  return expr;
}

template <typename T> PatternPtr makePattern(SourceSpan span, T node) {
  auto pattern = std::make_unique<Pattern>();
  pattern->span = std::move(span);
  pattern->node = std::move(node);
  return pattern;
}

template <typename T> TypePtr makeType(SourceSpan span, T node) {
  auto type = std::make_unique<TypeNode>();
  type->span = std::move(span);
  type->node = std::move(node);
  return type;
}

template <typename T> StmtPtr makeStatement(SourceSpan span, T node) {
  auto statement = std::make_unique<Statement>();
  statement->span = std::move(span);
  statement->node = std::move(node);
  return statement;
}

bool isLiteralToken(TokenKind kind) {
  return kind == TokenKind::IntegerLiteral ||
         kind == TokenKind::FloatLiteral ||
         kind == TokenKind::StringLiteral ||
         kind == TokenKind::CharLiteral || kind == TokenKind::TrueLiteral ||
         kind == TokenKind::FalseLiteral;
}

bool isAssignmentOperator(TokenKind kind, AssignOperator &result) {
  switch (kind) {
  case TokenKind::Equal:
    result = AssignOperator::Assign;
    return true;
  case TokenKind::PlusEqual:
    result = AssignOperator::Add;
    return true;
  case TokenKind::MinusEqual:
    result = AssignOperator::Subtract;
    return true;
  case TokenKind::StarEqual:
    result = AssignOperator::Multiply;
    return true;
  case TokenKind::SlashEqual:
    result = AssignOperator::Divide;
    return true;
  case TokenKind::PercentEqual:
    result = AssignOperator::Remainder;
    return true;
  case TokenKind::PlusPercentEqual:
    result = AssignOperator::AddWrapping;
    return true;
  case TokenKind::MinusPercentEqual:
    result = AssignOperator::SubtractWrapping;
    return true;
  case TokenKind::StarPercentEqual:
    result = AssignOperator::MultiplyWrapping;
    return true;
  case TokenKind::AmpEqual:
    result = AssignOperator::BitAnd;
    return true;
  case TokenKind::PipeEqual:
    result = AssignOperator::BitOr;
    return true;
  case TokenKind::CaretEqual:
    result = AssignOperator::BitXor;
    return true;
  case TokenKind::ShiftLeftEqual:
    result = AssignOperator::ShiftLeft;
    return true;
  case TokenKind::ShiftRightEqual:
    result = AssignOperator::ShiftRight;
    return true;
  default:
    return false;
  }
}

bool binaryOperatorInfo(TokenKind kind, BinaryOperator &op, int &precedence,
                        bool &rightAssociative, bool &nonChainable) {
  rightAssociative = false;
  nonChainable = false;
  switch (kind) {
  case TokenKind::Star:
    op = BinaryOperator::Multiply;
    precedence = 12;
    return true;
  case TokenKind::Slash:
    op = BinaryOperator::Divide;
    precedence = 12;
    return true;
  case TokenKind::Percent:
    op = BinaryOperator::Remainder;
    precedence = 12;
    return true;
  case TokenKind::StarPercent:
    op = BinaryOperator::MultiplyWrapping;
    precedence = 12;
    return true;
  case TokenKind::Plus:
    op = BinaryOperator::Add;
    precedence = 11;
    return true;
  case TokenKind::Minus:
    op = BinaryOperator::Subtract;
    precedence = 11;
    return true;
  case TokenKind::PlusPercent:
    op = BinaryOperator::AddWrapping;
    precedence = 11;
    return true;
  case TokenKind::MinusPercent:
    op = BinaryOperator::SubtractWrapping;
    precedence = 11;
    return true;
  case TokenKind::ShiftLeft:
    op = BinaryOperator::ShiftLeft;
    precedence = 10;
    return true;
  case TokenKind::ShiftRight:
    op = BinaryOperator::ShiftRight;
    precedence = 10;
    return true;
  case TokenKind::Amp:
    op = BinaryOperator::BitAnd;
    precedence = 9;
    return true;
  case TokenKind::Caret:
    op = BinaryOperator::BitXor;
    precedence = 8;
    return true;
  case TokenKind::Pipe:
    op = BinaryOperator::BitOr;
    precedence = 7;
    return true;
  case TokenKind::DotDot:
    op = BinaryOperator::RangeExclusive;
    precedence = 6;
    nonChainable = true;
    return true;
  case TokenKind::DotDotEqual:
    op = BinaryOperator::RangeInclusive;
    precedence = 6;
    nonChainable = true;
    return true;
  case TokenKind::Less:
    op = BinaryOperator::Less;
    precedence = 5;
    nonChainable = true;
    return true;
  case TokenKind::LessEqual:
    op = BinaryOperator::LessEqual;
    precedence = 5;
    nonChainable = true;
    return true;
  case TokenKind::Greater:
    op = BinaryOperator::Greater;
    precedence = 5;
    nonChainable = true;
    return true;
  case TokenKind::GreaterEqual:
    op = BinaryOperator::GreaterEqual;
    precedence = 5;
    nonChainable = true;
    return true;
  case TokenKind::EqualEqual:
    op = BinaryOperator::Equal;
    precedence = 4;
    nonChainable = true;
    return true;
  case TokenKind::NotEqual:
    op = BinaryOperator::NotEqual;
    precedence = 4;
    nonChainable = true;
    return true;
  case TokenKind::AmpAmp:
    op = BinaryOperator::LogicalAnd;
    precedence = 3;
    return true;
  case TokenKind::PipePipe:
    op = BinaryOperator::LogicalOr;
    precedence = 2;
    return true;
  case TokenKind::Implication:
    op = BinaryOperator::Implication;
    precedence = 1;
    rightAssociative = true;
    return true;
  default:
    return false;
  }
}

bool isNonChainableBinary(BinaryOperator op) {
  switch (op) {
  case BinaryOperator::RangeExclusive:
  case BinaryOperator::RangeInclusive:
  case BinaryOperator::Less:
  case BinaryOperator::LessEqual:
  case BinaryOperator::Greater:
  case BinaryOperator::GreaterEqual:
  case BinaryOperator::Equal:
  case BinaryOperator::NotEqual:
    return true;
  default:
    return false;
  }
}

std::vector<Token> filterNewlines(std::vector<Token> tokens) {
  std::vector<Token> filtered;
  filtered.reserve(tokens.size());
  std::vector<TokenKind> stack;
  for (auto &token : tokens) {
    if (token.kind == TokenKind::Newline && !stack.empty() &&
        (stack.back() == TokenKind::LParen ||
         stack.back() == TokenKind::LBracket)) {
      continue;
    }
    if (token.kind == TokenKind::LParen ||
        token.kind == TokenKind::LBracket ||
        token.kind == TokenKind::LBrace) {
      stack.push_back(token.kind);
    } else if (token.kind == TokenKind::RParen ||
               token.kind == TokenKind::RBracket ||
               token.kind == TokenKind::RBrace) {
      const TokenKind open =
          token.kind == TokenKind::RParen
              ? TokenKind::LParen
              : (token.kind == TokenKind::RBracket ? TokenKind::LBracket
                                                   : TokenKind::LBrace);
      if (!stack.empty() && stack.back() == open) {
        stack.pop_back();
      } else if (!stack.empty()) {
        stack.pop_back();
      }
    }
    filtered.push_back(std::move(token));
  }
  if (filtered.empty() || filtered.back().kind != TokenKind::EndOfFile) {
    SourcePosition eof;
    if (!filtered.empty())
      eof = filtered.back().span.end;
    Token token;
    token.kind = TokenKind::EndOfFile;
    token.span = SourceSpan{"", eof, eof};
    filtered.push_back(std::move(token));
  }
  return filtered;
}

class Parser {
public:
  Parser(std::string file, std::vector<Token> tokens,
         std::vector<SyntaxDiagnostic> diagnostics = {})
      : file_(std::move(file)),
        tokens_(filterNewlines(std::move(tokens))),
        diagnostics_(std::move(diagnostics)) {
    lastEnd_ = tokens_[0].span.begin;
  }

  ParseResult parseFile();
  ExprPtr parseStandaloneExpression();
  std::vector<SyntaxDiagnostic> takeDiagnostics() {
    return std::move(diagnostics_);
  }

private:
  const Token &tok(std::size_t look = 0) const;
  bool at(TokenKind kind) const;
  bool atContextual(std::string_view word) const;
  bool match(TokenKind kind);
  bool matchContextual(std::string_view word);
  void advance();
  SourcePosition currentBegin() const;
  SourceSpan spanFrom(SourcePosition begin) const;
  void diagnose(SyntaxDiagnosticCode code, SourceSpan span, std::string message);
  void diagnoseHere(SyntaxDiagnosticCode code, std::string message);
  bool expect(TokenKind kind, std::string message);
  Identifier expectIdentifier(std::string message);
  Identifier pathSegment();
  void skipNewlines();
  bool atStatementEnd() const;
  bool atCloseAngle() const;
  bool consumeCloseAngle();
  bool expectCloseAngle(std::string message);
  Literal literalFromToken(const Token &token);
  std::string decodedStringLiteral(const Token &token);

  bool canStartItem() const;
  bool startsRecordOrEnum() const;
  void synchronizeItem();
  void synchronizeStatement();
  bool continuesPostfixAfterNewline() const;
  bool hasStructLiteralAngleArguments() const;
  bool isCaptureListStart() const;
  bool isNamedTypeExpr(const Expr &expr) const;
  TypePtr takeNamedTypeFromExpr(ExprPtr expr);

  // Declarations.
  std::vector<DocComment> parseDocComments();
  std::vector<DocComment> parseModuleDocComments();
  SourceSpan docBlockSpan(const std::vector<DocComment> &docs) const;
  bool nextNonDocTokenIs(TokenKind kind) const;
  void consumeMisplacedModuleDocs();
  std::optional<Item> parseItem();
  void parseUseDecl(std::vector<UseDecl> &uses);
  std::vector<Annotation> parseAnnotations(bool requireNewline = true);
  Annotation parseAnnotation();
  Visibility parseVisibility();
  bool parseGenericParametersOptional(std::vector<GenericParameter> &out);
  GenericParameter parseGenericParameter();
  std::vector<TypePtr> parseBounds();
  GenericArgument parseGenericArgument();
  std::vector<GenericArgument> parseGenericArgumentsAfterLess();
  TypePtr parseType();
  TypePtr parseNamedType();
  NamedType parseNamedTypeValue();
  TypePtr parseFunctionType();
  FunctionTypeParameter parseFunctionTypeParameter();
  ReturnType parseReturnType();
  SourcePath parseSourcePath();
  std::vector<Parameter> parseParameterList();
  Parameter parseParameter();
  FunctionSignature parseFunctionSignature();
  FunctionDecl parseFunctionDecl(Visibility visibility, bool isConst,
                                 bool isAsync);
  std::optional<std::variant<RecordDecl, EnumDecl>>
  parseRecordOrEnum(Visibility visibility, SourcePosition begin);
  RecordDecl parseRecordDecl(Visibility visibility, bool isCopy, ViewKind view,
                             SourcePosition begin);
  EnumDecl parseEnumDecl(Visibility visibility, bool isCopy,
                         SourcePosition begin);
  std::vector<StructField> parseStructFieldsBody();
  InterfaceDecl parseInterfaceDecl(Visibility visibility);
  ImplDecl parseImplDecl(bool isTrust, SourcePosition begin);
  TypeAliasDecl parseTypeAliasDecl(Visibility visibility);
  ConstantDecl parseConstantDecl(Visibility visibility);
  StaticDecl parseStaticDecl(Visibility visibility);
  ForeignDecl parseForeignDecl(Visibility visibility, SourcePosition begin);
  CompositionDecl parseCompositionDecl();
  ExampleDecl parseExampleDecl();

  // Statements and blocks.
  BlockPtr parseBlock();
  StmtPtr parseStatement();
  StmtPtr parseBindingStatement(bool mutableBinding);
  StmtPtr parseConstantStatement();
  StmtPtr parseWhileStatement(std::optional<Identifier> label,
                              SourcePosition begin);
  StmtPtr parseForStatement(std::optional<Identifier> label,
                            SourcePosition begin);

  // Patterns.
  PatternPtr parsePattern(bool allowStructPayload);
  PatternPtr parsePatternAtom(bool allowStructPayload);
  std::vector<FieldPattern> parsePatternFieldList();

  // Expressions.
  ExprPtr parseExpression(bool stopAtBrace = false);
  ExprPtr parseBinaryExpression(int minPrecedence, bool stopAtBrace);
  ExprPtr parsePrefix(bool stopAtBrace);
  ExprPtr parseAwait(bool stopAtBrace);
  ExprPtr parsePostfix(bool stopAtBrace, bool awaitOperand);
  ExprPtr parseAtom(bool stopAtBrace);
  ExprPtr parseParenOrTupleExpr();
  ExprPtr parseArrayExpr();
  ExprPtr parseClosureExpr();
  ClosureParameter parseClosureParameter();
  ExprPtr parseStringExprFromToken(const Token &token);
  ExprPtr parseInterpolationExpression(const StringPartToken &part);
  ExprPtr parseHoleExpr();
  ExprPtr parseIfExpr();
  ExprPtr parseMatchExpr();
  ExprPtr parseLoopExpr(std::optional<Identifier> label);
  ExprPtr parseTrustBlockExpr();
  ExprPtr parseBlockExpr();
  ExprPtr parseStructLiteralExpr(TypePtr type, SourcePosition begin);
  ExprPtr parseAccessPlace();

  struct ItemRecoverySignal {};
  struct ItemRecoveryScope {
    Parser &parser;
    std::size_t startPos;

    ItemRecoveryScope(Parser &owner, std::size_t start)
        : parser(owner), startPos(start) {
      parser.itemRecoveryActive_ = true;
      parser.itemRecoveryStartPos_ = startPos;
      parser.itemRecoveryDiagBaseline_ = parser.diagnostics_.size();
    }
    ~ItemRecoveryScope() { parser.itemRecoveryActive_ = false; }
  };

  std::string file_;
  std::vector<Token> tokens_;
  std::size_t pos_ = 0;
  SourcePosition lastEnd_;
  std::vector<SyntaxDiagnostic> diagnostics_;
  int exampleDepth_ = 0;
  bool itemRecoveryActive_ = false;
  std::size_t itemRecoveryStartPos_ = 0;
  std::size_t itemRecoveryDiagBaseline_ = 0;
};

const Token &Parser::tok(std::size_t look) const {
  const std::size_t index = pos_ + look;
  if (index >= tokens_.size())
    return tokens_.back();
  return tokens_[index];
}

bool Parser::at(TokenKind kind) const { return tok().kind == kind; }

bool Parser::atContextual(std::string_view word) const {
  return at(TokenKind::Identifier) && tok().text == word;
}

void Parser::advance() {
  if (itemRecoveryActive_ && pos_ > itemRecoveryStartPos_ &&
      diagnostics_.size() > itemRecoveryDiagBaseline_ &&
      tok().span.begin.column == 1 && canStartItem()) {
    throw ItemRecoverySignal{};
  }
  if (pos_ + 1 < tokens_.size()) {
    lastEnd_ = tokens_[pos_].span.end;
    ++pos_;
    return;
  }
  lastEnd_ = tokens_.back().span.end;
}

bool Parser::match(TokenKind kind) {
  if (!at(kind))
    return false;
  advance();
  return true;
}

bool Parser::matchContextual(std::string_view word) {
  if (!atContextual(word))
    return false;
  advance();
  return true;
}

SourcePosition Parser::currentBegin() const { return tok().span.begin; }

SourceSpan Parser::spanFrom(SourcePosition begin) const {
  return SourceSpan{file_, begin, lastEnd_};
}

void Parser::diagnose(SyntaxDiagnosticCode code, SourceSpan span,
                      std::string message) {
  diagnostics_.push_back(
      SyntaxDiagnostic{code, std::move(span), std::move(message)});
}

void Parser::diagnoseHere(SyntaxDiagnosticCode code, std::string message) {
  diagnose(code, tok().span, std::move(message));
}

bool Parser::expect(TokenKind kind, std::string message) {
  if (at(kind)) {
    advance();
    return true;
  }
  diagnose(SyntaxDiagnosticCode::MissingSymbol, tok().span,
           std::move(message) + ", found " +
               std::string(tokenKindName(tok().kind)));
  return false;
}

Identifier Parser::expectIdentifier(std::string message) {
  if (at(TokenKind::Identifier)) {
    Identifier identifier{tok().text, tok().span};
    advance();
    return identifier;
  }
  diagnose(SyntaxDiagnosticCode::MissingSymbol, tok().span,
           std::move(message) + ", found " +
               std::string(tokenKindName(tok().kind)));
  return Identifier{"", tok().span};
}

Identifier Parser::pathSegment() {
  if (at(TokenKind::Identifier) || at(TokenKind::KwSelfType) ||
      at(TokenKind::KwVar)) {
    Identifier identifier{tok().text, tok().span};
    advance();
    return identifier;
  }
  diagnose(SyntaxDiagnosticCode::MissingSymbol, tok().span,
           "expected path segment, found " +
               std::string(tokenKindName(tok().kind)));
  return Identifier{"", tok().span};
}

void Parser::skipNewlines() {
  while (at(TokenKind::Newline))
    advance();
}

bool Parser::atStatementEnd() const {
  return at(TokenKind::Newline) || at(TokenKind::RBrace) ||
         at(TokenKind::EndOfFile) || at(TokenKind::Semicolon);
}

bool Parser::atCloseAngle() const {
  return at(TokenKind::Greater) || at(TokenKind::ShiftRight);
}

bool Parser::consumeCloseAngle() {
  if (at(TokenKind::Greater)) {
    advance();
    return true;
  }
  if (at(TokenKind::ShiftRight)) {
    Token &token = tokens_[pos_];
    const SourceSpan original = token.span;
    const SourcePosition consumedEnd{original.begin.offset + 1,
                                     original.begin.line,
                                     original.begin.column + 1};
    lastEnd_ = consumedEnd;
    token.kind = TokenKind::Greater;
    token.span.begin = consumedEnd;
    token.text = ">";
    token.raw = ">";
    return true;
  }
  return false;
}

bool Parser::expectCloseAngle(std::string message) {
  if (consumeCloseAngle())
    return true;
  diagnose(SyntaxDiagnosticCode::MissingSymbol, tok().span,
           std::move(message) + ", found " +
               std::string(tokenKindName(tok().kind)));
  return false;
}

Literal Parser::literalFromToken(const Token &token) {
  Literal literal;
  literal.span = token.span;
  literal.suffix = token.suffix;
  literal.raw = token.raw;
  switch (token.kind) {
  case TokenKind::IntegerLiteral:
    literal.kind = Literal::Kind::Integer;
    if (const auto *value = std::get_if<std::uint64_t>(&token.value))
      literal.integerValue = *value;
    break;
  case TokenKind::FloatLiteral:
    literal.kind = Literal::Kind::Float;
    if (const auto *value = std::get_if<double>(&token.value))
      literal.floatValue = *value;
    break;
  case TokenKind::CharLiteral:
    literal.kind = Literal::Kind::Character;
    if (const auto *value = std::get_if<char32_t>(&token.value))
      literal.charValue = *value;
    break;
  case TokenKind::TrueLiteral:
    literal.kind = Literal::Kind::Boolean;
    literal.boolValue = true;
    break;
  case TokenKind::FalseLiteral:
    literal.kind = Literal::Kind::Boolean;
    literal.boolValue = false;
    break;
  case TokenKind::StringLiteral:
    literal.kind = Literal::Kind::String;
    if (const auto *parts =
            std::get_if<std::vector<StringPartToken>>(&token.value)) {
      for (const auto &part : *parts) {
        if (!part.interpolation)
          literal.stringValue += part.text;
      }
    }
    break;
  default:
    break;
  }
  return literal;
}

std::string Parser::decodedStringLiteral(const Token &token) {
  std::string result;
  if (const auto *parts =
          std::get_if<std::vector<StringPartToken>>(&token.value)) {
    for (const auto &part : *parts) {
      if (part.interpolation) {
        diagnose(SyntaxDiagnosticCode::SyntaxNotAllowed, part.span,
                 "string interpolation is not allowed in this context");
        continue;
      }
      result += part.text;
    }
  }
  return result;
}

bool Parser::canStartItem() const {
  switch (tok().kind) {
  case TokenKind::DocComment:
  case TokenKind::KwPub:
  case TokenKind::KwPkg:
  case TokenKind::KwFun:
  case TokenKind::KwConst:
  case TokenKind::KwAsync:
  case TokenKind::KwStruct:
  case TokenKind::KwEnum:
  case TokenKind::KwCopy:
  case TokenKind::KwMut:
  case TokenKind::KwInterface:
  case TokenKind::KwImpl:
  case TokenKind::KwType:
  case TokenKind::KwStatic:
  case TokenKind::KwTrust:
  case TokenKind::KwAnnotation:
  case TokenKind::KwExample:
  case TokenKind::At:
    return true;
  default:
    return atContextual("view");
  }
}

bool Parser::startsRecordOrEnum() const {
  if (at(TokenKind::KwStruct) || at(TokenKind::KwEnum) ||
      at(TokenKind::KwCopy)) {
    return true;
  }
  if (at(TokenKind::KwMut) && tok(1).kind == TokenKind::Identifier &&
      tok(1).text == "view") {
    return true;
  }
  return atContextual("view");
}

void Parser::synchronizeItem() {
  int braceDepth = 0;
  while (!at(TokenKind::EndOfFile)) {
    const TokenKind kind = tok().kind;
    if (kind == TokenKind::Newline && braceDepth == 0) {
      advance();
      return;
    }
    if (kind == TokenKind::LBrace) {
      ++braceDepth;
    } else if (kind == TokenKind::RBrace) {
      if (braceDepth > 0)
        --braceDepth;
      else
        return;
    }
    advance();
  }
}

void Parser::synchronizeStatement() {
  int parenDepth = 0;
  int bracketDepth = 0;
  int braceDepth = 0;
  while (!at(TokenKind::EndOfFile)) {
    const TokenKind kind = tok().kind;
    if (kind == TokenKind::Newline && parenDepth == 0 &&
        bracketDepth == 0 && braceDepth == 0) {
      advance();
      return;
    }
    if (kind == TokenKind::RBrace && parenDepth == 0 && bracketDepth == 0 &&
        braceDepth == 0) {
      return;
    }
    if (kind == TokenKind::LParen) {
      ++parenDepth;
    } else if (kind == TokenKind::RParen && parenDepth > 0) {
      --parenDepth;
    } else if (kind == TokenKind::LBracket) {
      ++bracketDepth;
    } else if (kind == TokenKind::RBracket && bracketDepth > 0) {
      --bracketDepth;
    } else if (kind == TokenKind::LBrace) {
      ++braceDepth;
    } else if (kind == TokenKind::RBrace && braceDepth > 0) {
      --braceDepth;
    }
    advance();
  }
}

bool Parser::continuesPostfixAfterNewline() const {
  if (!at(TokenKind::Newline))
    return false;
  std::size_t index = 0;
  while (tok(index).kind == TokenKind::Newline)
    ++index;
  if (tok(index).kind != TokenKind::Dot)
    return false;
  const Token &after = tok(index + 1);
  if (after.kind == TokenKind::IntegerLiteral)
    return true;
  if (after.kind == TokenKind::Identifier && !after.text.empty()) {
    const char first = after.text.front();
    return first >= 'a' && first <= 'z';
  }
  return false;
}

bool Parser::hasStructLiteralAngleArguments() const {
  if (!at(TokenKind::Less))
    return false;
  int depth = 0;
  std::size_t index = 0;
  while (true) {
    const TokenKind kind = tok(index).kind;
    if (kind == TokenKind::EndOfFile || kind == TokenKind::Newline ||
        kind == TokenKind::Semicolon || kind == TokenKind::LBrace ||
        kind == TokenKind::RBrace) {
      return false;
    }
    if (kind == TokenKind::Less) {
      ++depth;
    } else if (kind == TokenKind::Greater) {
      --depth;
      if (depth == 0)
        return tok(index + 1).kind == TokenKind::LBrace;
      if (depth < 0)
        return false;
    } else if (kind == TokenKind::ShiftRight) {
      depth -= 2;
      if (depth == 0)
        return tok(index + 1).kind == TokenKind::LBrace;
      if (depth < 0)
        return false;
    }
    ++index;
  }
}

bool Parser::isCaptureListStart() const {
  if (!at(TokenKind::LBracket))
    return false;
  int depth = 0;
  std::size_t index = 0;
  while (true) {
    const TokenKind kind = tok(index).kind;
    if (kind == TokenKind::EndOfFile)
      return false;
    if (kind == TokenKind::LBracket) {
      ++depth;
    } else if (kind == TokenKind::RBracket) {
      --depth;
      if (depth == 0)
        return tok(index + 1).kind == TokenKind::LBrace;
    }
    ++index;
  }
}

bool Parser::isNamedTypeExpr(const Expr &expr) const {
  if (std::holds_alternative<NameExpr>(expr.node))
    return true;
  if (const auto *field = std::get_if<FieldExpr>(&expr.node)) {
    return !field->tupleIndex && field->object != nullptr &&
           isNamedTypeExpr(*field->object);
  }
  if (const auto *generic = std::get_if<GenericArgsExpr>(&expr.node)) {
    return generic->base != nullptr && isNamedTypeExpr(*generic->base);
  }
  return false;
}

TypePtr Parser::takeNamedTypeFromExpr(ExprPtr expr) {
  if (!expr)
    return nullptr;
  if (auto *name = std::get_if<NameExpr>(&expr->node)) {
    NamedType named;
    named.path.push_back(std::move(name->name));
    return makeType(expr->span, std::move(named));
  }
  if (auto *field = std::get_if<FieldExpr>(&expr->node)) {
    if (field->tupleIndex)
      return nullptr;
    TypePtr base = takeNamedTypeFromExpr(std::move(field->object));
    if (!base)
      return nullptr;
    auto *named = std::get_if<NamedType>(&base->node);
    if (!named)
      return nullptr;
    named->path.push_back(field->name);
    base->span = expr->span;
    return base;
  }
  if (auto *generic = std::get_if<GenericArgsExpr>(&expr->node)) {
    TypePtr base = takeNamedTypeFromExpr(std::move(generic->base));
    if (!base)
      return nullptr;
    auto *named = std::get_if<NamedType>(&base->node);
    if (!named)
      return nullptr;
    named->arguments = std::move(generic->arguments);
    named->hasArguments = true;
    base->span = expr->span;
    return base;
  }
  return nullptr;
}

std::vector<DocComment> Parser::parseDocComments() {
  std::vector<DocComment> docs;
  while (at(TokenKind::DocComment)) {
    docs.push_back(DocComment{tok().text, tok().span});
    advance();
    if (at(TokenKind::Newline))
      skipNewlines();
  }
  return docs;
}

std::vector<DocComment> Parser::parseModuleDocComments() {
  std::vector<DocComment> docs;
  while (at(TokenKind::ModuleDocComment)) {
    docs.push_back(DocComment{tok().text, tok().span});
    advance();
    if (at(TokenKind::Newline))
      skipNewlines();
  }
  return docs;
}

SourceSpan
Parser::docBlockSpan(const std::vector<DocComment> &docs) const {
  if (docs.empty())
    return tok().span;
  return SourceSpan{file_, docs.front().span.begin, docs.back().span.end};
}

bool Parser::nextNonDocTokenIs(TokenKind kind) const {
  std::size_t index = 0;
  while (tok(index).kind == TokenKind::DocComment ||
         tok(index).kind == TokenKind::Newline) {
    ++index;
  }
  return tok(index).kind == kind;
}

void Parser::consumeMisplacedModuleDocs() {
  while (at(TokenKind::ModuleDocComment)) {
    const auto misplaced = parseModuleDocComments();
    diagnose(SyntaxDiagnosticCode::SyntaxNotAllowed, docBlockSpan(misplaced),
             "module doc comment '//!' is only allowed at the top of a file");
    skipNewlines();
  }
}

ParseResult Parser::parseFile() {
  ParseResult result;
  skipNewlines();
  result.file.docs = parseModuleDocComments();
  skipNewlines();
  while (at(TokenKind::KwUse) || at(TokenKind::ModuleDocComment) ||
         (at(TokenKind::DocComment) && nextNonDocTokenIs(TokenKind::KwUse))) {
    if (at(TokenKind::ModuleDocComment)) {
      consumeMisplacedModuleDocs();
      continue;
    }
    if (at(TokenKind::DocComment)) {
      const auto misplaced = parseDocComments();
      diagnose(SyntaxDiagnosticCode::SyntaxNotAllowed, docBlockSpan(misplaced),
               "doc comment '///' cannot attach to 'use' declaration; use "
               "'//!' for module documentation");
      skipNewlines();
      continue;
    }
    parseUseDecl(result.file.uses);
    if (at(TokenKind::Newline)) {
      skipNewlines();
    } else if (at(TokenKind::EndOfFile)) {
      break;
    } else if (at(TokenKind::Semicolon)) {
      diagnoseHere(SyntaxDiagnosticCode::SyntaxNotAllowed,
                   "statements and declarations are separated by newlines, "
                   "not ';'");
      advance();
      skipNewlines();
    } else {
      diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                   "expected newline after use declaration, found " +
                       std::string(tokenKindName(tok().kind)));
    }
  }

  while (!at(TokenKind::EndOfFile)) {
    skipNewlines();
    if (at(TokenKind::EndOfFile))
      break;
    if (at(TokenKind::ModuleDocComment)) {
      consumeMisplacedModuleDocs();
      continue;
    }
    const std::size_t before = pos_;
    const std::size_t diagBefore = diagnostics_.size();
    auto item = parseItem();
    if (item)
      result.file.items.push_back(std::move(*item));

    if (at(TokenKind::Newline)) {
      skipNewlines();
    } else if (at(TokenKind::EndOfFile)) {
      break;
    } else if (at(TokenKind::Semicolon)) {
      diagnoseHere(SyntaxDiagnosticCode::SyntaxNotAllowed,
                   "statements and declarations are separated by newlines, "
                   "not ';'");
      advance();
      skipNewlines();
    } else {
      if (diagnostics_.size() == diagBefore) {
        diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                     "expected newline after declaration, found " +
                         std::string(tokenKindName(tok().kind)));
      }
      if (!canStartItem())
        synchronizeItem();
    }
    if (pos_ == before) {
      if (!at(TokenKind::EndOfFile))
        advance();
      else
        break;
    }
  }

  result.file.file = file_;
  result.file.span = SourceSpan{file_, SourcePosition{}, tokens_.back().span.end};
  result.diagnostics = std::move(diagnostics_);
  std::stable_sort(
      result.diagnostics.begin(), result.diagnostics.end(),
      [](const SyntaxDiagnostic &a, const SyntaxDiagnostic &b) {
        return std::make_tuple(a.span.begin.offset, a.span.end.offset,
                               static_cast<std::uint8_t>(a.code), a.message) <
               std::make_tuple(b.span.begin.offset, b.span.end.offset,
                               static_cast<std::uint8_t>(b.code), b.message);
      });
  return result;
}

ExprPtr Parser::parseStandaloneExpression() {
  skipNewlines();
  ExprPtr expression = parseExpression(false);
  skipNewlines();
  if (!at(TokenKind::EndOfFile)) {
    diagnoseHere(SyntaxDiagnosticCode::SyntaxNotAllowed,
                 "unexpected token in interpolation expression, found " +
                     std::string(tokenKindName(tok().kind)));
  }
  return expression;
}

void Parser::parseUseDecl(std::vector<UseDecl> &uses) {
  const SourcePosition begin = currentBegin();
  expect(TokenKind::KwUse, "expected 'use'");
  UseDecl decl;
  if (!at(TokenKind::Identifier) && !at(TokenKind::KwSelfType) &&
      !at(TokenKind::KwVar)) {
    diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                 "expected module path after 'use', found " +
                     std::string(tokenKindName(tok().kind)));
    decl.span = spanFrom(begin);
    uses.push_back(std::move(decl));
    return;
  }
  decl.path.push_back(pathSegment());
  while (at(TokenKind::Dot)) {
    if (tok(1).kind == TokenKind::LBrace) {
      advance(); // '.'
      decl.hasGroup = true;
      advance(); // '{'
      skipNewlines();
      while (!at(TokenKind::RBrace) && !at(TokenKind::EndOfFile)) {
        skipNewlines();
        if (at(TokenKind::RBrace))
          break;
        if (at(TokenKind::Identifier) || at(TokenKind::KwSelfType) ||
            at(TokenKind::KwVar)) {
          decl.group.push_back(pathSegment());
        } else {
          diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                       "expected imported name, found " +
                           std::string(tokenKindName(tok().kind)));
          if (!at(TokenKind::Comma))
            break;
        }
        skipNewlines();
        if (match(TokenKind::Comma)) {
          skipNewlines();
          continue;
        }
        break;
      }
      if (decl.group.empty()) {
        diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                     "expected at least one imported name");
      }
      expect(TokenKind::RBrace, "expected '}' to close use group");
      break;
    }
    advance(); // '.'
    skipNewlines();
    if (at(TokenKind::Identifier) || at(TokenKind::KwSelfType) ||
        at(TokenKind::KwVar)) {
      decl.path.push_back(pathSegment());
    } else {
      diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                   "expected path segment after '.', found " +
                       std::string(tokenKindName(tok().kind)));
      break;
    }
  }
  decl.span = spanFrom(begin);
  uses.push_back(std::move(decl));
}

std::vector<Annotation> Parser::parseAnnotations(bool requireNewline) {
  std::vector<Annotation> result;
  while (at(TokenKind::At)) {
    while (at(TokenKind::At))
      result.push_back(parseAnnotation());
    if (at(TokenKind::Newline)) {
      skipNewlines();
    } else if (at(TokenKind::EndOfFile)) {
      break;
    } else if (requireNewline) {
      diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                   "expected newline after annotation line, found " +
                       std::string(tokenKindName(tok().kind)));
    }
  }
  return result;
}

Annotation Parser::parseAnnotation() {
  const SourcePosition begin = currentBegin();
  expect(TokenKind::At, "expected '@'");
  Annotation annotation;
  annotation.name = expectIdentifier("expected annotation name");
  if (match(TokenKind::LParen)) {
    skipNewlines();
    if (!at(TokenKind::RParen)) {
      while (true) {
        skipNewlines();
        if (at(TokenKind::RParen))
          break;
        annotation.arguments.push_back(parseExpression(false));
        skipNewlines();
        if (match(TokenKind::Comma)) {
          skipNewlines();
          continue;
        }
        break;
      }
    }
    skipNewlines();
    expect(TokenKind::RParen, "expected ')' to close annotation arguments");
  }
  annotation.span = spanFrom(begin);
  return annotation;
}

Visibility Parser::parseVisibility() {
  if (match(TokenKind::KwPub))
    return Visibility::Public;
  if (match(TokenKind::KwPkg))
    return Visibility::Package;
  return Visibility::Private;
}

bool Parser::parseGenericParametersOptional(
    std::vector<GenericParameter> &out) {
  if (!at(TokenKind::Less))
    return false;
  advance();
  skipNewlines();
  while (true) {
    skipNewlines();
    if (atCloseAngle())
      break;
    out.push_back(parseGenericParameter());
    skipNewlines();
    if (match(TokenKind::Comma)) {
      skipNewlines();
      continue;
    }
    break;
  }
  if (out.empty()) {
    diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                 "expected at least one generic parameter");
  }
  expectCloseAngle("expected '>' to close generic parameter list");
  return true;
}

GenericParameter Parser::parseGenericParameter() {
  const SourcePosition begin = currentBegin();
  GenericParameter parameter;
  if (match(TokenKind::KwConst)) {
    parameter.kind = GenericParameter::Kind::Const;
    parameter.name = expectIdentifier("expected const generic parameter name");
    expect(TokenKind::Colon,
           "expected ':' after const generic parameter name");
    skipNewlines();
    parameter.constType = parseType();
  } else {
    parameter.kind = GenericParameter::Kind::Type;
    parameter.name = expectIdentifier("expected generic parameter name");
    if (match(TokenKind::Colon)) {
      skipNewlines();
      parameter.bounds = parseBounds();
    }
    if (match(TokenKind::Equal)) {
      skipNewlines();
      parameter.defaultType = parseType();
    }
  }
  parameter.span = spanFrom(begin);
  return parameter;
}

std::vector<TypePtr> Parser::parseBounds() {
  std::vector<TypePtr> bounds;
  if (!at(TokenKind::Identifier) && !at(TokenKind::KwSelfType)) {
    diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                 "expected constraint name, found " +
                     std::string(tokenKindName(tok().kind)));
    return bounds;
  }
  bounds.push_back(parseNamedType());
  while (match(TokenKind::Plus)) {
    skipNewlines();
    bounds.push_back(parseNamedType());
  }
  return bounds;
}

GenericArgument Parser::parseGenericArgument() {
  const SourcePosition begin = currentBegin();
  if (at(TokenKind::LBrace)) {
    advance();
    skipNewlines();
    ExprPtr expression = parseExpression(false);
    skipNewlines();
    expect(TokenKind::RBrace,
           "expected '}' to close const generic argument expression");
    GenericArgument argument;
    argument.kind = GenericArgument::Kind::ConstExpression;
    argument.expression = std::move(expression);
    argument.span = spanFrom(begin);
    return argument;
  }
  if (isLiteralToken(tok().kind)) {
    const Token token = tok();
    advance();
    GenericArgument argument;
    argument.kind = GenericArgument::Kind::Literal;
    argument.literal = literalFromToken(token);
    argument.span = spanFrom(begin);
    return argument;
  }
  GenericArgument argument;
  argument.kind = GenericArgument::Kind::Type;
  argument.type = parseType();
  argument.span = spanFrom(begin);
  return argument;
}

std::vector<GenericArgument> Parser::parseGenericArgumentsAfterLess() {
  expect(TokenKind::Less, "expected '<'");
  std::vector<GenericArgument> arguments;
  skipNewlines();
  while (true) {
    skipNewlines();
    if (atCloseAngle())
      break;
    arguments.push_back(parseGenericArgument());
    skipNewlines();
    if (match(TokenKind::Comma)) {
      skipNewlines();
      continue;
    }
    break;
  }
  if (arguments.empty()) {
    diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                 "expected at least one generic argument");
  }
  expectCloseAngle("expected '>' to close type arguments");
  return arguments;
}

NamedType Parser::parseNamedTypeValue() {
  NamedType result;
  if (!at(TokenKind::Identifier) && !at(TokenKind::KwSelfType)) {
    diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                 "expected type name, found " +
                     std::string(tokenKindName(tok().kind)));
    return result;
  }
  result.path.push_back(pathSegment());
  while (at(TokenKind::Dot)) {
    advance();
    skipNewlines();
    if (at(TokenKind::Identifier) || at(TokenKind::KwSelfType)) {
      result.path.push_back(pathSegment());
    } else {
      diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                   "expected type path segment after '.', found " +
                       std::string(tokenKindName(tok().kind)));
      break;
    }
  }
  if (at(TokenKind::Less)) {
    result.hasArguments = true;
    result.arguments = parseGenericArgumentsAfterLess();
  }
  return result;
}

TypePtr Parser::parseNamedType() {
  const SourcePosition begin = currentBegin();
  if (!at(TokenKind::Identifier) && !at(TokenKind::KwSelfType)) {
    diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                 "expected type, found " +
                     std::string(tokenKindName(tok().kind)));
    return makeType(tok().span, InvalidType{});
  }
  NamedType named = parseNamedTypeValue();
  return makeType(spanFrom(begin), std::move(named));
}

TypePtr Parser::parseType() {
  const SourcePosition begin = currentBegin();
  if (at(TokenKind::KwDyn)) {
    advance();
    TypePtr inner = parseNamedType();
    if (auto *named = std::get_if<NamedType>(&inner->node)) {
      DynType dyn;
      dyn.named = std::move(*named);
      return makeType(spanFrom(begin), std::move(dyn));
    }
    return makeType(spanFrom(begin), InvalidType{});
  }
  if (at(TokenKind::KwFun)) {
    return parseFunctionType();
  }
  if (at(TokenKind::LParen)) {
    advance();
    skipNewlines();
    std::vector<TypePtr> elements;
    if (!at(TokenKind::RParen)) {
      while (true) {
        skipNewlines();
        if (at(TokenKind::RParen))
          break;
        elements.push_back(parseType());
        skipNewlines();
        if (match(TokenKind::Comma)) {
          skipNewlines();
          continue;
        }
        break;
      }
    }
    skipNewlines();
    expect(TokenKind::RParen, "expected ')' to close tuple type");
    TupleType tuple;
    tuple.elements = std::move(elements);
    return makeType(spanFrom(begin), std::move(tuple));
  }
  return parseNamedType();
}

FunctionTypeParameter Parser::parseFunctionTypeParameter() {
  const SourcePosition begin = currentBegin();
  FunctionTypeParameter parameter;
  if (match(TokenKind::KwMut)) {
    parameter.access = AccessMode::Mut;
  } else if (match(TokenKind::KwMove)) {
    parameter.access = AccessMode::Move;
  }
  if (at(TokenKind::Identifier) && tok(1).kind == TokenKind::Colon) {
    parameter.name = Identifier{tok().text, tok().span};
    advance();
    advance(); // ':'
  }
  parameter.type = parseType();
  parameter.span = spanFrom(begin);
  return parameter;
}

TypePtr Parser::parseFunctionType() {
  const SourcePosition begin = currentBegin();
  expect(TokenKind::KwFun, "expected 'fun'");
  expect(TokenKind::LParen, "expected '(' in function type");
  skipNewlines();
  std::vector<FunctionTypeParameter> parameters;
  if (!at(TokenKind::RParen)) {
    while (true) {
      skipNewlines();
      if (at(TokenKind::RParen))
        break;
      parameters.push_back(parseFunctionTypeParameter());
      skipNewlines();
      if (match(TokenKind::Comma)) {
        skipNewlines();
        continue;
      }
      break;
    }
  }
  skipNewlines();
  expect(TokenKind::RParen, "expected ')' to close function type parameters");
  std::optional<ReturnType> returnType;
  if (at(TokenKind::Arrow))
    returnType = parseReturnType();
  FunctionType functionType;
  functionType.parameters = std::move(parameters);
  functionType.returnType = std::move(returnType);
  functionType.span = spanFrom(begin);
  return makeType(spanFrom(begin), std::move(functionType));
}

ReturnType Parser::parseReturnType() {
  const SourcePosition begin = currentBegin();
  ReturnType result;
  expect(TokenKind::Arrow, "expected '->'");
  skipNewlines();
  if (match(TokenKind::KwMut)) {
    result.isMutable = true;
    skipNewlines();
  }
  result.type = parseType();
  if (atContextual("from")) {
    advance();
    while (true) {
      result.from.push_back(parseSourcePath());
      if (match(TokenKind::Comma)) {
        skipNewlines();
        if (!at(TokenKind::KwSelf) && !at(TokenKind::Identifier))
          break;
        continue;
      }
      break;
    }
  }
  result.span = spanFrom(begin);
  return result;
}

SourcePath Parser::parseSourcePath() {
  const SourcePosition begin = currentBegin();
  SourcePath sourcePath;
  if (at(TokenKind::KwSelf)) {
    sourcePath.segments.push_back(Identifier{"self", tok().span});
    advance();
  } else if (at(TokenKind::Identifier)) {
    sourcePath.segments.push_back(pathSegment());
  } else {
    diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                 "expected source path, found " +
                     std::string(tokenKindName(tok().kind)));
    sourcePath.span = spanFrom(begin);
    return sourcePath;
  }
  while (at(TokenKind::Dot)) {
    advance();
    skipNewlines();
    if (at(TokenKind::Identifier)) {
      sourcePath.segments.push_back(pathSegment());
    } else {
      diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                   "expected source path segment after '.', found " +
                       std::string(tokenKindName(tok().kind)));
      break;
    }
  }
  sourcePath.span = spanFrom(begin);
  return sourcePath;
}

Parameter Parser::parseParameter() {
  const SourcePosition begin = currentBegin();
  Parameter parameter;
  if (match(TokenKind::KwMut)) {
    parameter.access = AccessMode::Mut;
  } else if (match(TokenKind::KwMove)) {
    parameter.access = AccessMode::Move;
  }
  if (at(TokenKind::KwSelf)) {
    parameter.isSelf = true;
    parameter.name = Identifier{"self", tok().span};
    advance();
    parameter.span = spanFrom(begin);
    return parameter;
  }
  parameter.name = expectIdentifier("expected parameter name");
  expect(TokenKind::Colon, "expected ':' after parameter name");
  skipNewlines();
  parameter.type = parseType();
  parameter.span = spanFrom(begin);
  return parameter;
}

std::vector<Parameter> Parser::parseParameterList() {
  std::vector<Parameter> parameters;
  skipNewlines();
  if (at(TokenKind::RParen))
    return parameters;
  while (true) {
    skipNewlines();
    if (at(TokenKind::RParen))
      break;
    parameters.push_back(parseParameter());
    skipNewlines();
    if (match(TokenKind::Comma)) {
      skipNewlines();
      continue;
    }
    break;
  }
  return parameters;
}

FunctionSignature Parser::parseFunctionSignature() {
  const SourcePosition begin = currentBegin();
  expect(TokenKind::KwFun, "expected 'fun'");
  FunctionSignature signature;
  if (at(TokenKind::KwVar)) {
    signature.name = Identifier{"var", tok().span};
    advance();
  } else {
    signature.name = expectIdentifier("expected function name");
  }
  parseGenericParametersOptional(signature.generics);
  expect(TokenKind::LParen, "expected '(' after function name");
  signature.parameters = parseParameterList();
  skipNewlines();
  expect(TokenKind::RParen, "expected ')' after function parameters");
  if (at(TokenKind::Arrow))
    signature.returnType = parseReturnType();
  signature.span = spanFrom(begin);
  return signature;
}

FunctionDecl Parser::parseFunctionDecl(Visibility visibility, bool isConst,
                                       bool isAsync) {
  FunctionDecl declaration;
  const SourcePosition begin = currentBegin();
  declaration.visibility = visibility;
  declaration.isConst = isConst;
  declaration.isAsync = isAsync;
  if (isConst)
    expect(TokenKind::KwConst, "expected 'const'");
  if (isAsync)
    expect(TokenKind::KwAsync, "expected 'async'");
  declaration.signature = parseFunctionSignature();
  if (at(TokenKind::LBrace)) {
    declaration.body = parseBlock();
  } else if (!atStatementEnd()) {
    diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                 "expected function body or newline after signature, found " +
                     std::string(tokenKindName(tok().kind)));
  }
  declaration.span = spanFrom(begin);
  return declaration;
}

std::optional<std::variant<RecordDecl, EnumDecl>>
Parser::parseRecordOrEnum(Visibility visibility, SourcePosition begin) {
  bool isCopy = false;
  ViewKind view = ViewKind::None;
  if (match(TokenKind::KwCopy))
    isCopy = true;
  if (atContextual("view")) {
    advance();
    view = ViewKind::Shared;
  } else if (at(TokenKind::KwMut)) {
    advance();
    if (atContextual("view")) {
      advance();
      view = ViewKind::Mutable;
    } else {
      diagnoseHere(SyntaxDiagnosticCode::SyntaxNotAllowed,
                   "expected 'view' after 'mut', found " +
                       std::string(tokenKindName(tok().kind)));
      synchronizeItem();
      return std::nullopt;
    }
  }
  if (at(TokenKind::KwStruct)) {
    if (isCopy && view == ViewKind::Mutable) {
      diagnoseHere(SyntaxDiagnosticCode::SyntaxNotAllowed,
                   "'copy' cannot be combined with 'mut view'");
    }
    return std::variant<RecordDecl, EnumDecl>{
        parseRecordDecl(visibility, isCopy, view, begin)};
  }
  if (at(TokenKind::KwEnum)) {
    if (view != ViewKind::None) {
      diagnoseHere(SyntaxDiagnosticCode::SyntaxNotAllowed,
                   "'view' applies only to struct declarations");
    }
    return std::variant<RecordDecl, EnumDecl>{
        parseEnumDecl(visibility, isCopy, begin)};
  }
  diagnoseHere(SyntaxDiagnosticCode::SyntaxNotAllowed,
               "expected 'struct' or 'enum' after modifiers, found " +
                   std::string(tokenKindName(tok().kind)));
  synchronizeItem();
  return std::nullopt;
}

RecordDecl Parser::parseRecordDecl(Visibility visibility, bool isCopy,
                                   ViewKind view, SourcePosition begin) {
  RecordDecl declaration;
  declaration.visibility = visibility;
  declaration.isCopy = isCopy;
  declaration.view = view;
  expect(TokenKind::KwStruct, "expected 'struct'");
  declaration.name = expectIdentifier("expected struct name");
  parseGenericParametersOptional(declaration.generics);
  expect(TokenKind::LBrace, "expected '{' in struct declaration");
  skipNewlines();
  declaration.fields = parseStructFieldsBody();
  expect(TokenKind::RBrace, "expected '}' to close struct declaration");
  declaration.span = spanFrom(begin);
  return declaration;
}

EnumDecl Parser::parseEnumDecl(Visibility visibility, bool isCopy,
                               SourcePosition begin) {
  EnumDecl declaration;
  declaration.visibility = visibility;
  declaration.isCopy = isCopy;
  expect(TokenKind::KwEnum, "expected 'enum'");
  declaration.name = expectIdentifier("expected enum name");
  parseGenericParametersOptional(declaration.generics);
  expect(TokenKind::LBrace, "expected '{' in enum declaration");
  skipNewlines();
  while (!at(TokenKind::RBrace) && !at(TokenKind::EndOfFile)) {
    skipNewlines();
    if (at(TokenKind::RBrace))
      break;
    if (at(TokenKind::ModuleDocComment)) {
      consumeMisplacedModuleDocs();
      continue;
    }
    const std::size_t before = pos_;
    const SourcePosition variantBegin = currentBegin();
    EnumVariant variant;
    variant.docs = parseDocComments();
    skipNewlines();
    while (at(TokenKind::ModuleDocComment)) {
      consumeMisplacedModuleDocs();
      if (at(TokenKind::DocComment)) {
        auto moreDocs = parseDocComments();
        for (auto &doc : moreDocs)
          variant.docs.push_back(std::move(doc));
        skipNewlines();
      }
    }
    if (at(TokenKind::RBrace) || at(TokenKind::EndOfFile)) {
      if (!variant.docs.empty()) {
        diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                     "expected enum variant after doc comments, found " +
                         std::string(tokenKindName(tok().kind)));
      }
      break;
    }
    variant.name = expectIdentifier("expected enum variant name");
    if (at(TokenKind::LParen)) {
      advance();
      skipNewlines();
      variant.payloadKind = EnumVariant::PayloadKind::Positional;
      if (!at(TokenKind::RParen)) {
        while (true) {
          skipNewlines();
          if (at(TokenKind::RParen))
            break;
          variant.positional.push_back(parseType());
          skipNewlines();
          if (match(TokenKind::Comma)) {
            skipNewlines();
            continue;
          }
          break;
        }
      }
      skipNewlines();
      expect(TokenKind::RParen, "expected ')' to close enum variant payload");
    } else if (at(TokenKind::LBrace)) {
      advance();
      skipNewlines();
      variant.payloadKind = EnumVariant::PayloadKind::NamedFields;
      variant.fields = parseStructFieldsBody();
      expect(TokenKind::RBrace, "expected '}' to close enum variant fields");
    }
    variant.span = spanFrom(variantBegin);
    declaration.variants.push_back(std::move(variant));

    bool separated = false;
    while (at(TokenKind::Newline) || at(TokenKind::Comma)) {
      advance();
      separated = true;
    }
    if (!at(TokenKind::RBrace) && !at(TokenKind::EndOfFile) && !separated) {
      diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                   "expected newline or ',' between enum variants, found " +
                       std::string(tokenKindName(tok().kind)));
      if (pos_ == before)
        advance();
    }
  }
  expect(TokenKind::RBrace, "expected '}' to close enum declaration");
  declaration.span = spanFrom(begin);
  return declaration;
}

std::vector<StructField> Parser::parseStructFieldsBody() {
  std::vector<StructField> fields;
  skipNewlines();
  while (!at(TokenKind::RBrace) && !at(TokenKind::EndOfFile)) {
    skipNewlines();
    if (at(TokenKind::RBrace))
      break;
    if (at(TokenKind::ModuleDocComment)) {
      consumeMisplacedModuleDocs();
      continue;
    }
    const std::size_t before = pos_;
    const SourcePosition fieldBegin = currentBegin();
    StructField field;
    field.docs = parseDocComments();
    skipNewlines();
    while (at(TokenKind::ModuleDocComment)) {
      consumeMisplacedModuleDocs();
      if (at(TokenKind::DocComment)) {
        auto moreDocs = parseDocComments();
        for (auto &doc : moreDocs)
          field.docs.push_back(std::move(doc));
        skipNewlines();
      }
    }
    if (at(TokenKind::RBrace) || at(TokenKind::EndOfFile)) {
      if (!field.docs.empty()) {
        diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                     "expected field after doc comments, found " +
                         std::string(tokenKindName(tok().kind)));
      }
      break;
    }
    field.visibility = parseVisibility();
    field.name = expectIdentifier("expected field name");
    expect(TokenKind::Colon, "expected ':' after field name");
    skipNewlines();
    field.type = parseType();
    field.span = spanFrom(fieldBegin);
    fields.push_back(std::move(field));

    bool separated = false;
    while (at(TokenKind::Newline) || at(TokenKind::Comma)) {
      advance();
      separated = true;
    }
    if (!at(TokenKind::RBrace) && !at(TokenKind::EndOfFile) && !separated) {
      diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                   "expected newline or ',' between fields, found " +
                       std::string(tokenKindName(tok().kind)));
      if (pos_ == before)
        advance();
    }
  }
  return fields;
}

InterfaceDecl Parser::parseInterfaceDecl(Visibility visibility) {
  const SourcePosition begin = currentBegin();
  InterfaceDecl declaration;
  declaration.visibility = visibility;
  expect(TokenKind::KwInterface, "expected 'interface'");
  declaration.name = expectIdentifier("expected interface name");
  parseGenericParametersOptional(declaration.generics);
  if (match(TokenKind::Colon)) {
    skipNewlines();
    while (true) {
      skipNewlines();
      declaration.supertraits.push_back(parseNamedType());
      skipNewlines();
      if (match(TokenKind::Comma)) {
        skipNewlines();
        if (at(TokenKind::LBrace))
          break;
        continue;
      }
      break;
    }
  }
  expect(TokenKind::LBrace, "expected '{' in interface declaration");
  skipNewlines();
  while (!at(TokenKind::RBrace) && !at(TokenKind::EndOfFile)) {
    skipNewlines();
    if (at(TokenKind::RBrace))
      break;
    if (at(TokenKind::ModuleDocComment)) {
      consumeMisplacedModuleDocs();
      continue;
    }
    const std::size_t before = pos_;
    const std::size_t diagBefore = diagnostics_.size();
    const SourcePosition memberBegin = currentBegin();
    InterfaceMember member;
    member.docs = parseDocComments();
    skipNewlines();
    while (at(TokenKind::ModuleDocComment)) {
      consumeMisplacedModuleDocs();
      if (at(TokenKind::DocComment)) {
        auto moreDocs = parseDocComments();
        for (auto &doc : moreDocs)
          member.docs.push_back(std::move(doc));
        skipNewlines();
      }
    }
    if (at(TokenKind::RBrace) || at(TokenKind::EndOfFile)) {
      if (!member.docs.empty()) {
        diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                     "expected interface member after doc comments, found " +
                         std::string(tokenKindName(tok().kind)));
      }
      break;
    }
    member.annotations = parseAnnotations(false);
    skipNewlines();
    while (at(TokenKind::DocComment) || at(TokenKind::ModuleDocComment)) {
      if (at(TokenKind::ModuleDocComment)) {
        consumeMisplacedModuleDocs();
      } else {
        auto misplaced = parseDocComments();
        diagnose(SyntaxDiagnosticCode::SyntaxNotAllowed,
                 docBlockSpan(misplaced),
                 "doc comment '///' must precede annotations");
        for (auto &doc : misplaced)
          member.docs.push_back(std::move(doc));
        skipNewlines();
      }
      if (at(TokenKind::At)) {
        auto moreAnnotations = parseAnnotations(false);
        for (auto &ann : moreAnnotations)
          member.annotations.push_back(std::move(ann));
        skipNewlines();
      }
    }
    if (at(TokenKind::RBrace) || at(TokenKind::EndOfFile)) {
      if (!member.annotations.empty()) {
        diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                     "expected interface member after annotations, found " +
                         std::string(tokenKindName(tok().kind)));
      }
      break;
    }
    if (at(TokenKind::KwType)) {
      const SourcePosition typeBegin = currentBegin();
      advance();
      AssociatedType associated;
      associated.name = expectIdentifier("expected associated type name");
      if (match(TokenKind::Colon)) {
        skipNewlines();
        associated.bounds = parseBounds();
      }
      associated.span = spanFrom(typeBegin);
      member.declaration = std::move(associated);
    } else {
      bool isConst = false;
      bool isAsync = false;
      const bool nextIsFunction = tok(1).kind == TokenKind::KwFun;
      if (at(TokenKind::KwConst) && nextIsFunction)
        isConst = true;
      else if (at(TokenKind::KwAsync) && nextIsFunction)
        isAsync = true;
      FunctionDecl function =
          parseFunctionDecl(Visibility::Private, isConst, isAsync);
      member.declaration = std::move(function);
    }
    member.span = spanFrom(memberBegin);
    declaration.members.push_back(std::move(member));

    if (at(TokenKind::Newline)) {
      skipNewlines();
    } else if (at(TokenKind::RBrace) || at(TokenKind::EndOfFile)) {
      // Done.
    } else {
      if (diagnostics_.size() == diagBefore) {
        diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                     "expected newline after interface member, found " +
                         std::string(tokenKindName(tok().kind)));
      }
      if (pos_ == before && !at(TokenKind::EndOfFile))
        advance();
    }
  }
  expect(TokenKind::RBrace, "expected '}' to close interface declaration");
  declaration.span = spanFrom(begin);
  return declaration;
}

ImplDecl Parser::parseImplDecl(bool isTrust, SourcePosition begin) {
  ImplDecl declaration;
  declaration.isTrust = isTrust;
  if (isTrust)
    expect(TokenKind::KwTrust, "expected 'trust'");
  expect(TokenKind::KwImpl, "expected 'impl'");
  parseGenericParametersOptional(declaration.generics);
  TypePtr firstType = parseNamedType();
  if (match(TokenKind::KwFor)) {
    declaration.trait = std::move(firstType);
    declaration.type = parseNamedType();
  } else {
    declaration.type = std::move(firstType);
  }
  expect(TokenKind::LBrace, "expected '{' in implementation declaration");
  skipNewlines();
  while (!at(TokenKind::RBrace) && !at(TokenKind::EndOfFile)) {
    skipNewlines();
    if (at(TokenKind::RBrace))
      break;
    if (at(TokenKind::ModuleDocComment)) {
      consumeMisplacedModuleDocs();
      continue;
    }
    const std::size_t before = pos_;
    const std::size_t diagBefore = diagnostics_.size();
    const SourcePosition memberBegin = currentBegin();
    ImplMember member;
    member.docs = parseDocComments();
    skipNewlines();
    while (at(TokenKind::ModuleDocComment)) {
      consumeMisplacedModuleDocs();
      if (at(TokenKind::DocComment)) {
        auto moreDocs = parseDocComments();
        for (auto &doc : moreDocs)
          member.docs.push_back(std::move(doc));
        skipNewlines();
      }
    }
    if (at(TokenKind::RBrace) || at(TokenKind::EndOfFile)) {
      if (!member.docs.empty()) {
        diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                     "expected implementation member after doc comments, "
                     "found " +
                         std::string(tokenKindName(tok().kind)));
      }
      break;
    }
    member.annotations = parseAnnotations(false);
    skipNewlines();
    while (at(TokenKind::DocComment) || at(TokenKind::ModuleDocComment)) {
      if (at(TokenKind::ModuleDocComment)) {
        consumeMisplacedModuleDocs();
      } else {
        auto misplaced = parseDocComments();
        diagnose(SyntaxDiagnosticCode::SyntaxNotAllowed,
                 docBlockSpan(misplaced),
                 "doc comment '///' must precede annotations");
        for (auto &doc : misplaced)
          member.docs.push_back(std::move(doc));
        skipNewlines();
      }
      if (at(TokenKind::At)) {
        auto moreAnnotations = parseAnnotations(false);
        for (auto &ann : moreAnnotations)
          member.annotations.push_back(std::move(ann));
        skipNewlines();
      }
    }
    if (at(TokenKind::RBrace) || at(TokenKind::EndOfFile)) {
      if (!member.annotations.empty()) {
        diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                     "expected implementation member after annotations, "
                     "found " +
                         std::string(tokenKindName(tok().kind)));
      }
      break;
    }
    Visibility memberVisibility = parseVisibility();
    const bool nextIsFunction = tok(1).kind == TokenKind::KwFun;
    if (at(TokenKind::KwConst) && nextIsFunction) {
      FunctionDecl function =
          parseFunctionDecl(memberVisibility, true, false);
      member.declaration = std::move(function);
    } else if (at(TokenKind::KwAsync) && nextIsFunction) {
      FunctionDecl function =
          parseFunctionDecl(memberVisibility, false, true);
      member.declaration = std::move(function);
    } else if (at(TokenKind::KwFun)) {
      FunctionDecl function =
          parseFunctionDecl(memberVisibility, false, false);
      member.declaration = std::move(function);
    } else if (at(TokenKind::KwConst)) {
      ConstantDecl constant = parseConstantDecl(memberVisibility);
      member.declaration = std::move(constant);
    } else if (at(TokenKind::KwType)) {
      const SourcePosition aliasBegin = currentBegin();
      advance();
      ImplTypeAlias alias;
      alias.name = expectIdentifier("expected associated type name");
      expect(TokenKind::Equal, "expected '=' in associated type definition");
      skipNewlines();
      alias.type = parseType();
      alias.span = spanFrom(aliasBegin);
      member.declaration = std::move(alias);
    } else if (at(TokenKind::KwDestroy)) {
      const SourcePosition destroyBegin = currentBegin();
      advance();
      DestroyDecl destroy;
      destroy.body = parseBlock();
      destroy.span = spanFrom(destroyBegin);
      member.declaration = std::move(destroy);
    } else {
      diagnoseHere(SyntaxDiagnosticCode::SyntaxNotAllowed,
                   "expected implementation member, found " +
                       std::string(tokenKindName(tok().kind)));
      synchronizeStatement();
      if (pos_ == before && !at(TokenKind::EndOfFile))
        advance();
      continue;
    }
    member.span = spanFrom(memberBegin);
    declaration.members.push_back(std::move(member));

    if (at(TokenKind::Newline)) {
      skipNewlines();
    } else if (at(TokenKind::RBrace) || at(TokenKind::EndOfFile)) {
      // Done.
    } else {
      if (diagnostics_.size() == diagBefore) {
        diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                     "expected newline after implementation member, found " +
                         std::string(tokenKindName(tok().kind)));
      }
      if (pos_ == before && !at(TokenKind::EndOfFile))
        advance();
    }
  }
  expect(TokenKind::RBrace, "expected '}' to close implementation declaration");
  declaration.span = spanFrom(begin);
  return declaration;
}

TypeAliasDecl Parser::parseTypeAliasDecl(Visibility visibility) {
  const SourcePosition begin = currentBegin();
  TypeAliasDecl declaration;
  declaration.visibility = visibility;
  expect(TokenKind::KwType, "expected 'type'");
  declaration.name = expectIdentifier("expected type alias name");
  parseGenericParametersOptional(declaration.generics);
  expect(TokenKind::Equal, "expected '=' in type alias declaration");
  skipNewlines();
  declaration.type = parseType();
  declaration.span = spanFrom(begin);
  return declaration;
}

ConstantDecl Parser::parseConstantDecl(Visibility visibility) {
  const SourcePosition begin = currentBegin();
  ConstantDecl declaration;
  declaration.visibility = visibility;
  expect(TokenKind::KwConst, "expected 'const'");
  declaration.name = expectIdentifier("expected constant name");
  if (match(TokenKind::Colon)) {
    skipNewlines();
    declaration.type = parseType();
  }
  expect(TokenKind::Equal, "expected '=' in constant declaration");
  skipNewlines();
  declaration.value = parseExpression(false);
  declaration.span = spanFrom(begin);
  return declaration;
}

StaticDecl Parser::parseStaticDecl(Visibility visibility) {
  const SourcePosition begin = currentBegin();
  StaticDecl declaration;
  declaration.visibility = visibility;
  expect(TokenKind::KwStatic, "expected 'static'");
  declaration.name = expectIdentifier("expected static item name");
  expect(TokenKind::Colon, "expected ':' after static item name");
  skipNewlines();
  declaration.type = parseType();
  expect(TokenKind::Equal, "expected '=' in static declaration");
  skipNewlines();
  declaration.value = parseExpression(false);
  declaration.span = spanFrom(begin);
  return declaration;
}

ForeignDecl Parser::parseForeignDecl(Visibility visibility,
                                     SourcePosition begin) {
  ForeignDecl declaration;
  declaration.visibility = visibility;
  expect(TokenKind::KwExtern, "expected 'extern'");
  if (at(TokenKind::StringLiteral)) {
    const Token token = tok();
    advance();
    declaration.symbol = decodedStringLiteral(token);
  } else {
    diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                 "expected external symbol string after 'extern', found " +
                     std::string(tokenKindName(tok().kind)));
  }
  declaration.signature = parseFunctionSignature();
  declaration.span = spanFrom(begin);
  return declaration;
}

CompositionDecl Parser::parseCompositionDecl() {
  const SourcePosition begin = currentBegin();
  CompositionDecl declaration;
  expect(TokenKind::KwAnnotation, "expected 'annotation'");
  declaration.name = expectIdentifier("expected annotation name");
  expect(TokenKind::LBrace, "expected '{' in annotation declaration");
  skipNewlines();
  declaration.annotations = parseAnnotations(false);
  skipNewlines();
  if (declaration.annotations.empty()) {
    diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                 "expected at least one annotation in composition declaration");
  }
  expect(TokenKind::RBrace, "expected '}' to close annotation declaration");
  declaration.span = spanFrom(begin);
  return declaration;
}

ExampleDecl Parser::parseExampleDecl() {
  const SourcePosition begin = currentBegin();
  ExampleDecl declaration;
  expect(TokenKind::KwExample, "expected 'example'");
  declaration.name = expectIdentifier("expected example name");
  ++exampleDepth_;
  declaration.body = parseBlock();
  --exampleDepth_;
  declaration.span = spanFrom(begin);
  return declaration;
}

std::optional<Item> Parser::parseItem() {
  const SourcePosition itemBegin = currentBegin();
  Item item;
  item.docs = parseDocComments();
  skipNewlines();
  while (at(TokenKind::ModuleDocComment)) {
    consumeMisplacedModuleDocs();
    if (at(TokenKind::DocComment)) {
      auto moreDocs = parseDocComments();
      for (auto &doc : moreDocs)
        item.docs.push_back(std::move(doc));
      skipNewlines();
    }
  }
  if (at(TokenKind::EndOfFile) || at(TokenKind::RBrace)) {
    if (!item.docs.empty()) {
      diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                   "expected declaration after doc comments, found " +
                       std::string(tokenKindName(tok().kind)));
    }
    return std::nullopt;
  }
  item.annotations = parseAnnotations(true);
  skipNewlines();
  while (at(TokenKind::DocComment) || at(TokenKind::ModuleDocComment)) {
    if (at(TokenKind::ModuleDocComment)) {
      consumeMisplacedModuleDocs();
    } else {
      auto misplaced = parseDocComments();
      diagnose(SyntaxDiagnosticCode::SyntaxNotAllowed,
               docBlockSpan(misplaced),
               "doc comment '///' must precede annotations");
      for (auto &doc : misplaced)
        item.docs.push_back(std::move(doc));
      skipNewlines();
    }
    if (at(TokenKind::At)) {
      auto moreAnnotations = parseAnnotations(true);
      for (auto &ann : moreAnnotations)
        item.annotations.push_back(std::move(ann));
      skipNewlines();
    }
  }
  if (at(TokenKind::EndOfFile) || at(TokenKind::RBrace)) {
    if (!item.annotations.empty()) {
      diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                   "expected declaration after annotations, found " +
                       std::string(tokenKindName(tok().kind)));
    }
    return std::nullopt;
  }
  const SourcePosition declBegin = currentBegin();
  Visibility visibility = parseVisibility();

  try {
    ItemRecoveryScope recoveryScope(*this, pos_);
    if (startsRecordOrEnum()) {
      auto parsed = parseRecordOrEnum(visibility, declBegin);
      if (!parsed)
        return std::nullopt;
      if (auto *record = std::get_if<RecordDecl>(&*parsed)) {
        item.declaration = std::move(*record);
      } else {
        item.declaration = std::move(std::get<EnumDecl>(*parsed));
      }
    } else {
      bool valid = true;
      switch (tok().kind) {
      case TokenKind::KwFun:
        item.declaration = parseFunctionDecl(visibility, false, false);
        break;
      case TokenKind::KwAsync:
        if (tok(1).kind == TokenKind::KwFun) {
          item.declaration = parseFunctionDecl(visibility, false, true);
        } else {
          diagnoseHere(SyntaxDiagnosticCode::SyntaxNotAllowed,
                       "expected 'fun' after 'async', found " +
                           std::string(tokenKindName(tok(1).kind)));
          valid = false;
        }
        break;
      case TokenKind::KwConst:
        if (tok(1).kind == TokenKind::KwFun) {
          item.declaration = parseFunctionDecl(visibility, true, false);
        } else {
          item.declaration = parseConstantDecl(visibility);
        }
        break;
      case TokenKind::KwInterface:
        item.declaration = parseInterfaceDecl(visibility);
        break;
      case TokenKind::KwImpl:
        if (visibility != Visibility::Private) {
          diagnoseHere(SyntaxDiagnosticCode::SyntaxNotAllowed,
                       "implementation declarations do not take visibility");
        }
        item.declaration = parseImplDecl(false, declBegin);
        break;
      case TokenKind::KwTrust: {
        const SourcePosition trustBegin = currentBegin();
        if (tok(1).kind == TokenKind::KwImpl) {
          if (visibility != Visibility::Private) {
            diagnoseHere(SyntaxDiagnosticCode::SyntaxNotAllowed,
                         "implementation declarations do not take visibility");
          }
          item.declaration = parseImplDecl(true, trustBegin);
        } else if (tok(1).kind == TokenKind::KwExtern) {
          advance(); // 'trust'
          item.declaration = parseForeignDecl(visibility, trustBegin);
        } else {
          diagnoseHere(SyntaxDiagnosticCode::SyntaxNotAllowed,
                       "expected 'impl' or 'extern' after 'trust', found " +
                           std::string(tokenKindName(tok(1).kind)));
          valid = false;
        }
        break;
      }
      case TokenKind::KwType:
        item.declaration = parseTypeAliasDecl(visibility);
        break;
      case TokenKind::KwStatic:
        item.declaration = parseStaticDecl(visibility);
        break;
      case TokenKind::KwAnnotation:
        item.declaration = parseCompositionDecl();
        break;
      case TokenKind::KwExample:
        item.declaration = parseExampleDecl();
        break;
      default:
        diagnoseHere(SyntaxDiagnosticCode::SyntaxNotAllowed,
                     "expected declaration, found " +
                         std::string(tokenKindName(tok().kind)));
        synchronizeItem();
        return std::nullopt;
      }
      if (!valid) {
        synchronizeItem();
        return std::nullopt;
      }
    }
  } catch (const ItemRecoverySignal &) {
    return std::nullopt;
  }
  item.span = spanFrom(itemBegin);
  return item;
}

BlockPtr Parser::parseBlock() {
  const SourcePosition begin = currentBegin();
  auto block = std::make_unique<Block>();
  if (!expect(TokenKind::LBrace, "expected '{' to start block")) {
    block->span = spanFrom(begin);
    return block;
  }
  skipNewlines();
  while (!at(TokenKind::RBrace) && !at(TokenKind::EndOfFile)) {
    skipNewlines();
    if (at(TokenKind::RBrace) || at(TokenKind::EndOfFile))
      break;
    if (at(TokenKind::ModuleDocComment)) {
      consumeMisplacedModuleDocs();
      continue;
    }
    if (at(TokenKind::DocComment)) {
      const auto misplaced = parseDocComments();
      diagnose(SyntaxDiagnosticCode::SyntaxNotAllowed, docBlockSpan(misplaced),
               "doc comment '///' is not allowed inside a block");
      skipNewlines();
      continue;
    }
    const std::size_t before = pos_;
    const std::size_t diagBefore = diagnostics_.size();
    StmtPtr statement = parseStatement();
    if (statement)
      block->statements.push_back(std::move(statement));

    if (at(TokenKind::Newline)) {
      skipNewlines();
    } else if (at(TokenKind::RBrace) || at(TokenKind::EndOfFile)) {
      // Done.
    } else if (at(TokenKind::Semicolon)) {
      diagnoseHere(SyntaxDiagnosticCode::SyntaxNotAllowed,
                   "statements are separated by newlines, not ';'");
      advance();
      skipNewlines();
    } else if (diagnostics_.size() == diagBefore) {
      diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                   "expected newline or '}' after statement, found " +
                       std::string(tokenKindName(tok().kind)));
    }
    if (pos_ == before && !at(TokenKind::RBrace) &&
        !at(TokenKind::EndOfFile)) {
      advance();
    }
  }
  expect(TokenKind::RBrace, "expected '}' to close block");
  block->span = spanFrom(begin);
  return block;
}

StmtPtr Parser::parseStatement() {
  const SourcePosition begin = currentBegin();
  switch (tok().kind) {
  case TokenKind::KwLet:
    return parseBindingStatement(false);
  case TokenKind::KwVar:
    return parseBindingStatement(true);
  case TokenKind::KwConst:
    return parseConstantStatement();
  case TokenKind::KwReturn: {
    advance();
    ExprPtr value;
    if (!atStatementEnd())
      value = parseExpression(false);
    ReturnStatement statement;
    statement.value = std::move(value);
    return makeStatement(spanFrom(begin), std::move(statement));
  }
  case TokenKind::KwBreak: {
    advance();
    BreakStatement statement;
    if (at(TokenKind::Label)) {
      statement.label = Identifier{tok().text, tok().span};
      advance();
    }
    if (!atStatementEnd())
      statement.value = parseExpression(false);
    return makeStatement(spanFrom(begin), std::move(statement));
  }
  case TokenKind::KwContinue: {
    advance();
    ContinueStatement statement;
    if (at(TokenKind::Label)) {
      statement.label = Identifier{tok().text, tok().span};
      advance();
    }
    return makeStatement(spanFrom(begin), std::move(statement));
  }
  case TokenKind::KwWhile:
    return parseWhileStatement(std::nullopt, begin);
  case TokenKind::KwFor:
    return parseForStatement(std::nullopt, begin);
  case TokenKind::KwLoop: {
    advance();
    LoopExpr loop;
    loop.body = parseBlock();
    ExpressionStatement statement;
    statement.expression = makeExpr(spanFrom(begin), std::move(loop));
    return makeStatement(spanFrom(begin), std::move(statement));
  }
  case TokenKind::Label: {
    Identifier label{tok().text, tok().span};
    advance();
    expect(TokenKind::Colon, "expected ':' after loop label");
    if (at(TokenKind::KwWhile))
      return parseWhileStatement(label, begin);
    if (at(TokenKind::KwFor))
      return parseForStatement(label, begin);
    if (at(TokenKind::KwLoop)) {
      advance();
      LoopExpr loop;
      loop.label = std::move(label);
      loop.body = parseBlock();
      ExpressionStatement statement;
      statement.expression = makeExpr(spanFrom(begin), std::move(loop));
      return makeStatement(spanFrom(begin), std::move(statement));
    }
    diagnoseHere(SyntaxDiagnosticCode::SyntaxNotAllowed,
                 "label must precede a while, for, or loop statement");
    synchronizeStatement();
    return makeStatement(spanFrom(begin), InvalidStatement{});
  }
  default:
    break;
  }

  if (exampleDepth_ > 0 && atContextual("expect")) {
    advance();
    ExprPtr condition = parseExpression(false);
    ExpectStatement statement;
    statement.expression = std::move(condition);
    return makeStatement(spanFrom(begin), std::move(statement));
  }

  ExprPtr expression = parseExpression(false);
  AssignOperator assignOperator = AssignOperator::Assign;
  if (isAssignmentOperator(tok().kind, assignOperator)) {
    advance();
    skipNewlines();
    ExprPtr value = parseExpression(false);
    AssignmentStatement statement;
    statement.op = assignOperator;
    statement.target = std::move(expression);
    statement.value = std::move(value);
    return makeStatement(spanFrom(begin), std::move(statement));
  }
  if (expression && std::holds_alternative<InvalidExpr>(expression->node) &&
      !atStatementEnd()) {
    synchronizeStatement();
  }
  ExpressionStatement statement;
  statement.expression = std::move(expression);
  return makeStatement(spanFrom(begin), std::move(statement));
}

StmtPtr Parser::parseBindingStatement(bool mutableBinding) {
  const SourcePosition begin = currentBegin();
  advance(); // 'let' or 'var'
  BindingStatement statement;
  statement.mutableBinding = mutableBinding;
  statement.pattern = parsePattern(true);
  if (match(TokenKind::Colon)) {
    skipNewlines();
    statement.type = parseType();
  }
  if (match(TokenKind::Equal)) {
    skipNewlines();
    statement.initializer = parseExpression(false);
  }
  return makeStatement(spanFrom(begin), std::move(statement));
}

StmtPtr Parser::parseConstantStatement() {
  const SourcePosition begin = currentBegin();
  advance(); // 'const'
  ConstantStatement statement;
  statement.name = expectIdentifier("expected constant name");
  if (match(TokenKind::Colon)) {
    skipNewlines();
    statement.type = parseType();
  }
  expect(TokenKind::Equal, "expected '=' in constant statement");
  skipNewlines();
  statement.value = parseExpression(false);
  return makeStatement(spanFrom(begin), std::move(statement));
}

StmtPtr Parser::parseWhileStatement(std::optional<Identifier> label,
                                    SourcePosition begin) {
  expect(TokenKind::KwWhile, "expected 'while'");
  WhileStatement statement;
  statement.label = std::move(label);
  statement.condition = parseExpression(true);
  statement.body = parseBlock();
  return makeStatement(spanFrom(begin), std::move(statement));
}

StmtPtr Parser::parseForStatement(std::optional<Identifier> label,
                                  SourcePosition begin) {
  expect(TokenKind::KwFor, "expected 'for'");
  ForStatement statement;
  statement.label = std::move(label);
  if (match(TokenKind::KwMut)) {
    statement.access = AccessMode::Mut;
  } else if (match(TokenKind::KwMove)) {
    statement.access = AccessMode::Move;
  }
  statement.pattern = parsePattern(true);
  expect(TokenKind::KwIn, "expected 'in' in for statement");
  skipNewlines();
  statement.iterable = parseExpression(true);
  statement.body = parseBlock();
  return makeStatement(spanFrom(begin), std::move(statement));
}

std::vector<FieldPattern> Parser::parsePatternFieldList() {
  std::vector<FieldPattern> fields;
  expect(TokenKind::LBrace, "expected '{' in struct pattern");
  skipNewlines();
  while (!at(TokenKind::RBrace) && !at(TokenKind::EndOfFile)) {
    skipNewlines();
    if (at(TokenKind::RBrace))
      break;
    const std::size_t before = pos_;
    const SourcePosition fieldBegin = currentBegin();
    Identifier name = expectIdentifier("expected field name in pattern");
    PatternPtr pattern;
    if (match(TokenKind::Colon)) {
      skipNewlines();
      pattern = parsePattern(true);
    }
    fields.push_back(
        FieldPattern{std::move(name), std::move(pattern), spanFrom(fieldBegin)});
    bool separated = false;
    while (at(TokenKind::Newline) || at(TokenKind::Comma)) {
      advance();
      separated = true;
    }
    if (!at(TokenKind::RBrace) && !at(TokenKind::EndOfFile) && !separated) {
      diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                   "expected newline or ',' between pattern fields, found " +
                       std::string(tokenKindName(tok().kind)));
      if (pos_ == before)
        advance();
    }
  }
  expect(TokenKind::RBrace, "expected '}' to close struct pattern");
  return fields;
}

PatternPtr Parser::parsePattern(bool allowStructPayload) {
  const SourcePosition begin = currentBegin();
  PatternPtr first = parsePatternAtom(allowStructPayload);
  if (!at(TokenKind::Pipe))
    return first;
  OrPattern orPattern;
  orPattern.alternatives.push_back(std::move(first));
  while (match(TokenKind::Pipe)) {
    skipNewlines();
    orPattern.alternatives.push_back(parsePatternAtom(allowStructPayload));
  }
  return makePattern(spanFrom(begin), std::move(orPattern));
}

PatternPtr Parser::parsePatternAtom(bool allowStructPayload) {
  const SourcePosition begin = currentBegin();
  if (at(TokenKind::Identifier) && tok().text == "_") {
    const SourceSpan span = tok().span;
    advance();
    return makePattern(span, WildcardPattern{});
  }
  if (isLiteralToken(tok().kind)) {
    const Token lowerToken = tok();
    advance();
    Literal lower = literalFromToken(lowerToken);
    if (at(TokenKind::DotDot) || at(TokenKind::DotDotEqual)) {
      const bool inclusive = at(TokenKind::DotDotEqual);
      advance();
      Literal upper;
      if (isLiteralToken(tok().kind)) {
        const Token upperToken = tok();
        advance();
        upper = literalFromToken(upperToken);
      } else {
        diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                     "expected literal after range operator in pattern");
      }
      RangePattern range{std::move(lower), std::move(upper), inclusive};
      return makePattern(spanFrom(begin), std::move(range));
    }
    return makePattern(spanFrom(begin), LiteralPattern{std::move(lower)});
  }
  if (at(TokenKind::LParen)) {
    advance();
    skipNewlines();
    TuplePattern tuple;
    if (!at(TokenKind::RParen)) {
      while (true) {
        skipNewlines();
        if (at(TokenKind::RParen))
          break;
        tuple.elements.push_back(parsePattern(true));
        skipNewlines();
        if (match(TokenKind::Comma)) {
          skipNewlines();
          continue;
        }
        break;
      }
    }
    skipNewlines();
    expect(TokenKind::RParen, "expected ')' to close tuple pattern");
    return makePattern(spanFrom(begin), std::move(tuple));
  }
  if (at(TokenKind::Dot)) {
    advance();
    skipNewlines();
    PathPattern pathPattern;
    pathPattern.relative = true;
    if (at(TokenKind::Identifier) || at(TokenKind::KwSelfType)) {
      pathPattern.path.push_back(pathSegment());
    } else {
      diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                   "expected variant name after '.', found " +
                       std::string(tokenKindName(tok().kind)));
      return makePattern(spanFrom(begin), InvalidPattern{});
    }
    while (at(TokenKind::Dot)) {
      advance();
      skipNewlines();
      if (at(TokenKind::Identifier) || at(TokenKind::KwSelfType)) {
        pathPattern.path.push_back(pathSegment());
      } else {
        diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                     "expected pattern path segment after '.', found " +
                         std::string(tokenKindName(tok().kind)));
        break;
      }
    }
    if (at(TokenKind::LParen)) {
      pathPattern.payloadKind = PatternPayloadKind::Positional;
      advance();
      skipNewlines();
      while (true) {
        skipNewlines();
        if (at(TokenKind::RParen))
          break;
        pathPattern.positional.push_back(parsePattern(true));
        skipNewlines();
        if (match(TokenKind::Comma)) {
          skipNewlines();
          continue;
        }
        break;
      }
      skipNewlines();
      expect(TokenKind::RParen, "expected ')' to close pattern payload");
    } else if (at(TokenKind::LBrace) && allowStructPayload) {
      pathPattern.payloadKind = PatternPayloadKind::Struct;
      pathPattern.fields = parsePatternFieldList();
    }
    return makePattern(spanFrom(begin), std::move(pathPattern));
  }
  if (at(TokenKind::Identifier) || at(TokenKind::KwSelfType)) {
    std::vector<Identifier> path;
    path.push_back(pathSegment());
    while (at(TokenKind::Dot)) {
      advance();
      skipNewlines();
      if (at(TokenKind::Identifier) || at(TokenKind::KwSelfType)) {
        path.push_back(pathSegment());
      } else {
        diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                     "expected pattern path segment after '.', found " +
                         std::string(tokenKindName(tok().kind)));
        break;
      }
    }
    PatternPayloadKind payloadKind = PatternPayloadKind::None;
    std::vector<PatternPtr> positional;
    std::vector<FieldPattern> fields;
    if (at(TokenKind::LParen)) {
      payloadKind = PatternPayloadKind::Positional;
      advance();
      skipNewlines();
      while (true) {
        skipNewlines();
        if (at(TokenKind::RParen))
          break;
        positional.push_back(parsePattern(true));
        skipNewlines();
        if (match(TokenKind::Comma)) {
          skipNewlines();
          continue;
        }
        break;
      }
      skipNewlines();
      expect(TokenKind::RParen, "expected ')' to close pattern payload");
    } else if (at(TokenKind::LBrace) && allowStructPayload) {
      payloadKind = PatternPayloadKind::Struct;
      fields = parsePatternFieldList();
    }
    if (payloadKind == PatternPayloadKind::None && path.size() == 1 &&
        !path.front().name.empty() &&
        std::islower(static_cast<unsigned char>(path.front().name.front()))) {
      BindingPattern binding{std::move(path.front())};
      return makePattern(spanFrom(begin), std::move(binding));
    }
    PathPattern pathPattern;
    pathPattern.relative = false;
    pathPattern.path = std::move(path);
    pathPattern.payloadKind = payloadKind;
    pathPattern.positional = std::move(positional);
    pathPattern.fields = std::move(fields);
    return makePattern(spanFrom(begin), std::move(pathPattern));
  }
  diagnoseHere(SyntaxDiagnosticCode::SyntaxNotAllowed,
               "expected pattern, found " +
                   std::string(tokenKindName(tok().kind)));
  return makePattern(tok().span, InvalidPattern{});
}

ExprPtr Parser::parseExpression(bool stopAtBrace) {
  return parseBinaryExpression(1, stopAtBrace);
}

ExprPtr Parser::parseBinaryExpression(int minPrecedence, bool stopAtBrace) {
  ExprPtr left = parsePrefix(stopAtBrace);
  while (true) {
    if (at(TokenKind::Newline)) {
      std::size_t look = 0;
      while (tok(look).kind == TokenKind::Newline)
        ++look;
      BinaryOperator lookaheadOp = BinaryOperator::Add;
      int lookaheadPrecedence = 0;
      bool lookaheadRightAssociative = false;
      bool lookaheadNonChainable = false;
      if (tok(look).kind != TokenKind::Minus &&
          binaryOperatorInfo(tok(look).kind, lookaheadOp,
                             lookaheadPrecedence,
                             lookaheadRightAssociative,
                             lookaheadNonChainable) &&
          lookaheadPrecedence >= minPrecedence) {
        skipNewlines();
        continue;
      }
      break;
    }
    if (at(TokenKind::KwIs)) {
      constexpr int precedence = 5;
      if (precedence < minPrecedence)
        break;
      const SourcePosition begin = left->span.begin;
      advance();
      skipNewlines();
      PatternPtr pattern = parsePattern(!stopAtBrace);
      IsExpr isExpr;
      isExpr.expression = std::move(left);
      isExpr.pattern = std::move(pattern);
      left = makeExpr(spanFrom(begin), std::move(isExpr));
      continue;
    }

    BinaryOperator op = BinaryOperator::Add;
    int precedence = 0;
    bool rightAssociative = false;
    bool nonChainable = false;
    if (!binaryOperatorInfo(tok().kind, op, precedence, rightAssociative,
                            nonChainable)) {
      break;
    }
    if (precedence < minPrecedence)
      break;
    if (nonChainable) {
      if (const auto *previous = std::get_if<BinaryExpr>(&left->node)) {
        if (isNonChainableBinary(previous->op)) {
          diagnoseHere(SyntaxDiagnosticCode::SyntaxNotAllowed,
                       "comparison and range operators cannot be chained");
        }
      }
    }
    const SourcePosition begin = left->span.begin;
    advance();
    skipNewlines();
    ExprPtr right =
        parseBinaryExpression(rightAssociative ? precedence : precedence + 1,
                              stopAtBrace);
    BinaryExpr binary;
    binary.op = op;
    binary.left = std::move(left);
    binary.right = std::move(right);
    left = makeExpr(spanFrom(begin), std::move(binary));
  }
  return left;
}

ExprPtr Parser::parsePrefix(bool stopAtBrace) {
  const SourcePosition begin = currentBegin();
  if (at(TokenKind::Bang) || at(TokenKind::Minus) || at(TokenKind::Tilde)) {
    UnaryOperator op = UnaryOperator::LogicalNot;
    if (at(TokenKind::Minus))
      op = UnaryOperator::Negate;
    else if (at(TokenKind::Tilde))
      op = UnaryOperator::BitwiseNot;
    advance();
    ExprPtr operand = parsePrefix(stopAtBrace);
    UnaryExpr unary;
    unary.op = op;
    unary.operand = std::move(operand);
    return makeExpr(spanFrom(begin), std::move(unary));
  }
  if (at(TokenKind::KwAwait))
    return parseAwait(stopAtBrace);
  if (at(TokenKind::KwMut) || at(TokenKind::KwMove)) {
    const AccessMode access =
        at(TokenKind::KwMut) ? AccessMode::Mut : AccessMode::Move;
    advance();
    ExprPtr place = parseAccessPlace();
    AccessExpr accessExpr;
    accessExpr.access = access;
    accessExpr.place = std::move(place);
    return makeExpr(spanFrom(begin), std::move(accessExpr));
  }
  return parsePostfix(stopAtBrace, false);
}

ExprPtr Parser::parseAwait(bool stopAtBrace) {
  const SourcePosition begin = currentBegin();
  expect(TokenKind::KwAwait, "expected 'await'");
  skipNewlines();
  ExprPtr target = parsePostfix(stopAtBrace, true);
  ExprPtr result = makeExpr(spanFrom(begin), AwaitExpr{std::move(target)});
  while (at(TokenKind::Question)) {
    advance();
    TryExpr tried;
    tried.operand = std::move(result);
    result = makeExpr(spanFrom(begin), std::move(tried));
  }
  return result;
}

ExprPtr Parser::parsePostfix(bool stopAtBrace, bool awaitOperand) {
  ExprPtr expression = parseAtom(stopAtBrace);
  while (true) {
    if (at(TokenKind::Newline)) {
      if (continuesPostfixAfterNewline()) {
        skipNewlines();
        continue;
      }
      break;
    }
    if (at(TokenKind::Dot)) {
      const SourcePosition begin = expression->span.begin;
      advance();
      skipNewlines();
      if (at(TokenKind::Identifier) || at(TokenKind::KwVar)) {
        Identifier name{tok().text, tok().span};
        advance();
        FieldExpr field;
        field.object = std::move(expression);
        field.name = std::move(name);
        expression = makeExpr(spanFrom(begin), std::move(field));
      } else if (at(TokenKind::IntegerLiteral)) {
        const Token token = tok();
        advance();
        FieldExpr field;
        field.object = std::move(expression);
        field.tupleIndex = true;
        if (const auto *value = std::get_if<std::uint64_t>(&token.value))
          field.tupleIndexValue = *value;
        expression = makeExpr(spanFrom(begin), std::move(field));
      } else {
        diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                     "expected member name after '.', found " +
                         std::string(tokenKindName(tok().kind)));
        return expression;
      }
      continue;
    }
    if (at(TokenKind::LParen)) {
      const SourcePosition begin = expression->span.begin;
      advance();
      skipNewlines();
      std::vector<ExprPtr> arguments;
      if (!at(TokenKind::RParen)) {
        while (true) {
          skipNewlines();
          if (at(TokenKind::RParen))
            break;
          arguments.push_back(parseExpression(false));
          skipNewlines();
          if (match(TokenKind::Comma)) {
            skipNewlines();
            continue;
          }
          break;
        }
      }
      skipNewlines();
      expect(TokenKind::RParen, "expected ')' to close call arguments");
      CallExpr call;
      call.callee = std::move(expression);
      call.arguments = std::move(arguments);
      expression = makeExpr(spanFrom(begin), std::move(call));
      continue;
    }
    if (at(TokenKind::LBracket)) {
      const SourcePosition begin = expression->span.begin;
      advance();
      skipNewlines();
      ExprPtr index = parseExpression(false);
      skipNewlines();
      expect(TokenKind::RBracket, "expected ']' to close index expression");
      IndexExpr indexed;
      indexed.object = std::move(expression);
      indexed.index = std::move(index);
      expression = makeExpr(spanFrom(begin), std::move(indexed));
      continue;
    }
    if (at(TokenKind::ColonColon)) {
      const SourcePosition begin = expression->span.begin;
      advance();
      if (!at(TokenKind::Less)) {
        diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                     "expected '<' after '::' for explicit type arguments, "
                     "found " +
                         std::string(tokenKindName(tok().kind)));
        return expression;
      }
      std::vector<GenericArgument> arguments =
          parseGenericArgumentsAfterLess();
      GenericArgsExpr generic;
      generic.base = std::move(expression);
      generic.arguments = std::move(arguments);
      expression = makeExpr(spanFrom(begin), std::move(generic));
      continue;
    }
    if (at(TokenKind::KwAs)) {
      const SourcePosition begin = expression->span.begin;
      advance();
      skipNewlines();
      TypePtr type = parseType();
      CastExpr cast;
      cast.operand = std::move(expression);
      cast.type = std::move(type);
      expression = makeExpr(spanFrom(begin), std::move(cast));
      continue;
    }
    if (at(TokenKind::Question)) {
      if (awaitOperand) {
        const TokenKind next = tok(1).kind;
        if (next != TokenKind::Dot && next != TokenKind::LBracket &&
            next != TokenKind::LParen && next != TokenKind::ColonColon &&
            next != TokenKind::KwAs) {
          break;
        }
      }
      const SourcePosition begin = expression->span.begin;
      advance();
      TryExpr tried;
      tried.operand = std::move(expression);
      expression = makeExpr(spanFrom(begin), std::move(tried));
      continue;
    }
    if (at(TokenKind::Less) && !stopAtBrace && isNamedTypeExpr(*expression) &&
        hasStructLiteralAngleArguments()) {
      const SourcePosition begin = expression->span.begin;
      std::vector<GenericArgument> arguments =
          parseGenericArgumentsAfterLess();
      GenericArgsExpr generic;
      generic.base = std::move(expression);
      generic.arguments = std::move(arguments);
      expression = makeExpr(spanFrom(begin), std::move(generic));
      continue;
    }
    if (at(TokenKind::LBrace) && !stopAtBrace && isNamedTypeExpr(*expression)) {
      const SourcePosition begin = expression->span.begin;
      TypePtr type = takeNamedTypeFromExpr(std::move(expression));
      if (!type)
        break;
      expression = parseStructLiteralExpr(std::move(type), begin);
      continue;
    }
    break;
  }
  return expression;
}

ExprPtr Parser::parseAtom(bool stopAtBrace) {
  const SourcePosition begin = currentBegin();
  if (isLiteralToken(tok().kind)) {
    const Token token = tok();
    advance();
    if (token.kind == TokenKind::StringLiteral)
      return parseStringExprFromToken(token);
    LiteralExpr literal;
    literal.literal = literalFromToken(token);
    return makeExpr(token.span, std::move(literal));
  }
  switch (tok().kind) {
  case TokenKind::LParen:
    return parseParenOrTupleExpr();
  case TokenKind::LBracket:
    return parseArrayExpr();
  case TokenKind::Dot: {
    advance();
    Identifier name = expectIdentifier("expected variant name after '.'");
    EnumShortExpr shortExpr;
    shortExpr.name = std::move(name);
    return makeExpr(spanFrom(begin), std::move(shortExpr));
  }
  case TokenKind::KwHole:
    return parseHoleExpr();
  case TokenKind::Identifier: {
    Identifier name{tok().text, tok().span};
    advance();
    NameExpr named;
    named.name = std::move(name);
    return makeExpr(named.name.span, std::move(named));
  }
  case TokenKind::KwSelf: {
    Identifier name{"self", tok().span};
    advance();
    NameExpr named;
    named.name = std::move(name);
    return makeExpr(named.name.span, std::move(named));
  }
  case TokenKind::KwSelfType: {
    Identifier name{"Self", tok().span};
    advance();
    NameExpr named;
    named.name = std::move(name);
    return makeExpr(named.name.span, std::move(named));
  }
  case TokenKind::Pipe:
  case TokenKind::PipePipe:
    return parseClosureExpr();
  case TokenKind::KwTrust:
    return parseTrustBlockExpr();
  case TokenKind::KwIf:
    return parseIfExpr();
  case TokenKind::KwMatch:
    return parseMatchExpr();
  case TokenKind::KwLoop:
    return parseLoopExpr(std::nullopt);
  case TokenKind::Label: {
    Identifier label{tok().text, tok().span};
    advance();
    expect(TokenKind::Colon, "expected ':' after loop label");
    if (!at(TokenKind::KwLoop)) {
      diagnoseHere(SyntaxDiagnosticCode::SyntaxNotAllowed,
                   "expected 'loop' after label in expression, found " +
                       std::string(tokenKindName(tok().kind)));
      return makeExpr(spanFrom(begin), InvalidExpr{});
    }
    return parseLoopExpr(std::move(label));
  }
  default:
    diagnoseHere(SyntaxDiagnosticCode::SyntaxNotAllowed,
                 "expected expression, found " +
                     std::string(tokenKindName(tok().kind)));
    return makeExpr(tok().span, InvalidExpr{});
  }
  (void)stopAtBrace;
  return makeExpr(tok().span, InvalidExpr{});
}

ExprPtr Parser::parseParenOrTupleExpr() {
  const SourcePosition begin = currentBegin();
  expect(TokenKind::LParen, "expected '('");
  skipNewlines();
  if (match(TokenKind::RParen)) {
    return makeExpr(spanFrom(begin), TupleExpr{});
  }
  std::vector<ExprPtr> elements;
  elements.push_back(parseExpression(false));
  skipNewlines();
  bool isTuple = false;
  while (match(TokenKind::Comma)) {
    isTuple = true;
    skipNewlines();
    if (at(TokenKind::RParen))
      break;
    elements.push_back(parseExpression(false));
    skipNewlines();
  }
  expect(TokenKind::RParen, "expected ')' to close parenthesized expression");
  if (!isTuple && elements.size() == 1) {
    ParenExpr parenthesized;
    parenthesized.expression = std::move(elements.front());
    return makeExpr(spanFrom(begin), std::move(parenthesized));
  }
  TupleExpr tuple;
  tuple.elements = std::move(elements);
  return makeExpr(spanFrom(begin), std::move(tuple));
}

ExprPtr Parser::parseArrayExpr() {
  const SourcePosition begin = currentBegin();
  expect(TokenKind::LBracket, "expected '['");
  skipNewlines();
  ArrayExpr array;
  if (!at(TokenKind::RBracket)) {
    while (true) {
      skipNewlines();
      if (at(TokenKind::RBracket))
        break;
      array.elements.push_back(parseExpression(false));
      skipNewlines();
      if (match(TokenKind::Comma)) {
        skipNewlines();
        continue;
      }
      break;
    }
  }
  skipNewlines();
  expect(TokenKind::RBracket, "expected ']' to close array literal");
  return makeExpr(spanFrom(begin), std::move(array));
}

ClosureParameter Parser::parseClosureParameter() {
  const SourcePosition begin = currentBegin();
  ClosureParameter parameter;
  if (match(TokenKind::KwMut)) {
    parameter.access = AccessMode::Mut;
  } else if (match(TokenKind::KwMove)) {
    parameter.access = AccessMode::Move;
  }
  parameter.name = expectIdentifier("expected closure parameter name");
  if (match(TokenKind::Colon)) {
    skipNewlines();
    parameter.type = parseType();
  }
  parameter.span = spanFrom(begin);
  return parameter;
}

ExprPtr Parser::parseClosureExpr() {
  const SourcePosition begin = currentBegin();
  ClosureExpr closure;
  if (!match(TokenKind::PipePipe)) {
    expect(TokenKind::Pipe, "expected '|'");
    skipNewlines();
    if (!at(TokenKind::Pipe)) {
      while (true) {
        skipNewlines();
        if (at(TokenKind::Pipe))
          break;
        closure.parameters.push_back(parseClosureParameter());
        skipNewlines();
        if (match(TokenKind::Comma)) {
          skipNewlines();
          continue;
        }
        break;
      }
    }
    skipNewlines();
    expect(TokenKind::Pipe, "expected '|' to close closure parameters");
  }
  if (at(TokenKind::LBracket) && isCaptureListStart()) {
    closure.hasCaptureList = true;
    advance();
    skipNewlines();
    if (!at(TokenKind::RBracket)) {
      while (true) {
        skipNewlines();
        if (at(TokenKind::RBracket))
          break;
        Capture capture;
        capture.moveCapture = match(TokenKind::KwMove);
        capture.name = expectIdentifier("expected capture name");
        skipNewlines();
        closure.captures.push_back(std::move(capture));
        if (match(TokenKind::Comma)) {
          skipNewlines();
          continue;
        }
        break;
      }
    }
    skipNewlines();
    expect(TokenKind::RBracket, "expected ']' to close closure capture list");
    if (!at(TokenKind::LBrace)) {
      diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                   "closure with capture list must have a block body, found " +
                       std::string(tokenKindName(tok().kind)));
    }
  }
  if (at(TokenKind::LBrace)) {
    closure.body = parseBlockExpr();
  } else if (closure.hasCaptureList) {
    closure.body = makeExpr(tok().span, InvalidExpr{});
  } else {
    closure.body = parseExpression(false);
  }
  return makeExpr(spanFrom(begin), std::move(closure));
}

ExprPtr Parser::parseStringExprFromToken(const Token &token) {
  StringLiteralExpr stringLiteral;
  if (const auto *parts =
          std::get_if<std::vector<StringPartToken>>(&token.value)) {
    stringLiteral.parts.reserve(parts->size());
    for (const auto &part : *parts) {
      StringPartAst astPart;
      astPart.interpolation = part.interpolation;
      astPart.text = part.text;
      astPart.format = part.format;
      astPart.span = part.span;
      if (part.interpolation) {
        stringLiteral.hasInterpolation = true;
        astPart.expression = parseInterpolationExpression(part);
      }
      stringLiteral.parts.push_back(std::move(astPart));
    }
  }
  return makeExpr(token.span, std::move(stringLiteral));
}

ExprPtr Parser::parseInterpolationExpression(const StringPartToken &part) {
  LexResult lexed = lexSource(file_, part.text, part.span.begin);
  Parser sub(file_, std::move(lexed.tokens), std::move(lexed.diagnostics));
  ExprPtr expression = sub.parseStandaloneExpression();
  std::vector<SyntaxDiagnostic> subDiagnostics = sub.takeDiagnostics();
  diagnostics_.insert(diagnostics_.end(),
                      std::make_move_iterator(subDiagnostics.begin()),
                      std::make_move_iterator(subDiagnostics.end()));
  return expression;
}

ExprPtr Parser::parseHoleExpr() {
  const SourcePosition begin = currentBegin();
  expect(TokenKind::KwHole, "expected 'hole'");
  HoleExpr hole;
  if (match(TokenKind::LParen)) {
    skipNewlines();
    if (at(TokenKind::Identifier)) {
      hole.name = Identifier{tok().text, tok().span};
      advance();
    } else {
      diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                   "expected hole name, found " +
                       std::string(tokenKindName(tok().kind)));
    }
    skipNewlines();
    expect(TokenKind::RParen, "expected ')' after hole name");
  }
  return makeExpr(spanFrom(begin), std::move(hole));
}

ExprPtr Parser::parseIfExpr() {
  const SourcePosition begin = currentBegin();
  expect(TokenKind::KwIf, "expected 'if'");
  IfExpr ifExpr;
  ifExpr.condition = parseExpression(true);
  ifExpr.thenBlock = parseBlock();
  if (at(TokenKind::Newline)) {
    std::size_t look = 0;
    while (tok(look).kind == TokenKind::Newline)
      ++look;
    if (tok(look).kind == TokenKind::KwElse)
      skipNewlines();
  }
  if (match(TokenKind::KwElse)) {
    if (at(TokenKind::KwIf)) {
      ifExpr.elseIf = parseIfExpr();
    } else if (at(TokenKind::LBrace)) {
      ifExpr.elseBlock = parseBlock();
    } else {
      diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                   "expected block or 'if' after 'else', found " +
                       std::string(tokenKindName(tok().kind)));
    }
  }
  return makeExpr(spanFrom(begin), std::move(ifExpr));
}

ExprPtr Parser::parseMatchExpr() {
  const SourcePosition begin = currentBegin();
  expect(TokenKind::KwMatch, "expected 'match'");
  MatchExpr matchExpr;
  if (match(TokenKind::KwMut)) {
    matchExpr.access = AccessMode::Mut;
  } else if (match(TokenKind::KwMove)) {
    matchExpr.access = AccessMode::Move;
  }
  matchExpr.scrutinee = parseExpression(true);
  if (!at(TokenKind::LBrace)) {
    diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                 "expected '{' after match scrutinee, found " +
                     std::string(tokenKindName(tok().kind)));
    return makeExpr(spanFrom(begin), std::move(matchExpr));
  }
  advance();
  skipNewlines();
  while (!at(TokenKind::RBrace) && !at(TokenKind::EndOfFile)) {
    skipNewlines();
    if (at(TokenKind::RBrace))
      break;
    const std::size_t before = pos_;
    const std::size_t diagBefore = diagnostics_.size();
    const SourcePosition armBegin = currentBegin();
    MatchArm arm;
    arm.pattern = parsePattern(true);
    if (match(TokenKind::KwIf)) {
      skipNewlines();
      arm.guard = parseExpression(false);
    }
    expect(TokenKind::FatArrow, "expected '=>' in match arm");
    skipNewlines();
    if (at(TokenKind::KwReturn) || at(TokenKind::KwBreak) ||
        at(TokenKind::KwContinue)) {
      arm.statementBody = parseStatement();
    } else if (at(TokenKind::LBrace)) {
      arm.body = parseBlockExpr();
    } else {
      arm.body = parseExpression(false);
    }
    arm.span = spanFrom(armBegin);
    matchExpr.arms.push_back(std::move(arm));
    if (match(TokenKind::Comma)) {
      skipNewlines();
      continue;
    }
    if (at(TokenKind::Newline)) {
      skipNewlines();
      continue;
    }
    if (at(TokenKind::RBrace) || at(TokenKind::EndOfFile))
      break;
    if (diagnostics_.size() == diagBefore) {
      diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                   "expected newline or ',' after match arm, found " +
                       std::string(tokenKindName(tok().kind)));
    }
    if (pos_ == before && !at(TokenKind::EndOfFile))
      advance();
  }
  if (matchExpr.arms.empty()) {
    diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                 "expected at least one match arm");
  }
  expect(TokenKind::RBrace, "expected '}' to close match expression");
  return makeExpr(spanFrom(begin), std::move(matchExpr));
}

ExprPtr Parser::parseLoopExpr(std::optional<Identifier> label) {
  const SourcePosition begin =
      label ? label->span.begin : currentBegin();
  expect(TokenKind::KwLoop, "expected 'loop'");
  LoopExpr loop;
  loop.label = std::move(label);
  loop.body = parseBlock();
  return makeExpr(spanFrom(begin), std::move(loop));
}

ExprPtr Parser::parseTrustBlockExpr() {
  const SourcePosition begin = currentBegin();
  expect(TokenKind::KwTrust, "expected 'trust'");
  if (!at(TokenKind::LBrace)) {
    diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                 "expected '{' after 'trust', found " +
                     std::string(tokenKindName(tok().kind)));
    return makeExpr(spanFrom(begin), InvalidExpr{});
  }
  TrustBlockExpr trust;
  trust.body = parseBlock();
  return makeExpr(spanFrom(begin), std::move(trust));
}

ExprPtr Parser::parseBlockExpr() {
  const SourcePosition begin = currentBegin();
  BlockPtr block = parseBlock();
  BlockExpr blockExpr;
  blockExpr.block = std::move(block);
  return makeExpr(spanFrom(begin), std::move(blockExpr));
}

ExprPtr Parser::parseStructLiteralExpr(TypePtr type, SourcePosition begin) {
  StructLiteralExpr literal;
  literal.type = std::move(type);
  expect(TokenKind::LBrace, "expected '{' in struct literal");
  skipNewlines();
  if (at(TokenKind::DotDot)) {
    const SourcePosition baseBegin = currentBegin();
    advance();
    skipNewlines();
    BaseInitializer base;
    if (match(TokenKind::KwMut)) {
      base.access = AccessMode::Mut;
    } else if (match(TokenKind::KwMove)) {
      base.access = AccessMode::Move;
    }
    base.expression = parseExpression(false);
    base.span = spanFrom(baseBegin);
    literal.base = std::move(base);
    skipNewlines();
    if (match(TokenKind::Comma)) {
      skipNewlines();
    }
  }
  while (!at(TokenKind::RBrace) && !at(TokenKind::EndOfFile)) {
    skipNewlines();
    if (at(TokenKind::RBrace))
      break;
    const std::size_t before = pos_;
    const std::size_t diagBefore = diagnostics_.size();
    const SourcePosition entryBegin = currentBegin();
    InitializerEntry entry;
    if (at(TokenKind::Dot)) {
      advance();
      entry.key.relative = true;
      entry.key.name = expectIdentifier("expected key name after '.'");
    } else if (at(TokenKind::Identifier)) {
      entry.key.relative = false;
      entry.key.name = Identifier{tok().text, tok().span};
      advance();
    } else {
      diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                   "expected initializer entry, found " +
                       std::string(tokenKindName(tok().kind)));
      break;
    }
    if (match(TokenKind::Colon)) {
      skipNewlines();
      entry.value = parseExpression(false);
      entry.shorthand = false;
    } else {
      entry.shorthand = true;
    }
    entry.span = spanFrom(entryBegin);
    literal.entries.push_back(std::move(entry));

    if (match(TokenKind::Comma)) {
      skipNewlines();
      continue;
    }
    if (at(TokenKind::Newline)) {
      skipNewlines();
      if (at(TokenKind::RBrace))
        break;
    }
    if (at(TokenKind::RBrace) || at(TokenKind::EndOfFile))
      break;
    if (diagnostics_.size() == diagBefore) {
      diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                   "expected ',' between initializer entries, found " +
                       std::string(tokenKindName(tok().kind)));
    }
    if (pos_ == before && !at(TokenKind::EndOfFile))
      advance();
  }
  expect(TokenKind::RBrace, "expected '}' to close struct literal");
  return makeExpr(spanFrom(begin), std::move(literal));
}

ExprPtr Parser::parseAccessPlace() {
  const SourcePosition begin = currentBegin();
  ExprPtr expression;
  if (at(TokenKind::KwSelf)) {
    Identifier name{"self", tok().span};
    advance();
    NameExpr named;
    named.name = std::move(name);
    expression = makeExpr(named.name.span, std::move(named));
  } else if (at(TokenKind::Identifier)) {
    Identifier name{tok().text, tok().span};
    advance();
    NameExpr named;
    named.name = std::move(name);
    expression = makeExpr(named.name.span, std::move(named));
  } else {
    diagnoseHere(SyntaxDiagnosticCode::SyntaxNotAllowed,
                 "expected place expression after access modifier, found " +
                     std::string(tokenKindName(tok().kind)));
    return makeExpr(tok().span, InvalidExpr{});
  }
  while (true) {
    const SourcePosition exprBegin = expression->span.begin;
    if (at(TokenKind::Dot)) {
      advance();
      skipNewlines();
      if (at(TokenKind::Identifier)) {
        Identifier name{tok().text, tok().span};
        advance();
        FieldExpr field;
        field.object = std::move(expression);
        field.name = std::move(name);
        expression = makeExpr(spanFrom(exprBegin), std::move(field));
        continue;
      }
      if (at(TokenKind::IntegerLiteral)) {
        const Token token = tok();
        advance();
        FieldExpr field;
        field.object = std::move(expression);
        field.tupleIndex = true;
        if (const auto *value = std::get_if<std::uint64_t>(&token.value))
          field.tupleIndexValue = *value;
        expression = makeExpr(spanFrom(exprBegin), std::move(field));
        continue;
      }
      diagnoseHere(SyntaxDiagnosticCode::MissingSymbol,
                   "expected field name after '.' in place expression, "
                   "found " +
                       std::string(tokenKindName(tok().kind)));
      break;
    }
    if (at(TokenKind::LBracket)) {
      advance();
      skipNewlines();
      ExprPtr index = parseExpression(false);
      skipNewlines();
      expect(TokenKind::RBracket,
             "expected ']' to close index in place expression");
      IndexExpr indexed;
      indexed.object = std::move(expression);
      indexed.index = std::move(index);
      expression = makeExpr(spanFrom(exprBegin), std::move(indexed));
      continue;
    }
    break;
  }
  (void)begin;
  return expression;
}

} // namespace

ParseResult parseSource(const std::string &file, std::string_view source) {
  LexResult lexed = lexSource(file, source);
  Parser parser(file, std::move(lexed.tokens), std::move(lexed.diagnostics));
  return parser.parseFile();
}

} // namespace zeno::stage0::frontend
