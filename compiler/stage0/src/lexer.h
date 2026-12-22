#pragma once

#include "source_ast.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace zeno::stage0::frontend {

enum class TokenKind : std::uint8_t {
  EndOfFile,
  Newline,
  DocComment,
  ModuleDocComment,
  Identifier,
  IntegerLiteral,
  FloatLiteral,
  StringLiteral,
  CharLiteral,
  TrueLiteral,
  FalseLiteral,
  Label,

  KwFun,
  KwLet,
  KwVar,
  KwConst,
  KwStatic,
  KwStruct,
  KwEnum,
  KwInterface,
  KwImpl,
  KwType,
  KwUse,
  KwPub,
  KwPkg,
  KwCopy,
  KwDyn,
  KwMut,
  KwMove,
  KwSelf,
  KwSelfType,
  KwIf,
  KwElse,
  KwMatch,
  KwWhile,
  KwFor,
  KwIn,
  KwLoop,
  KwBreak,
  KwContinue,
  KwReturn,
  KwIs,
  KwAs,
  KwTrust,
  KwExtern,
  KwAsync,
  KwAwait,
  KwDestroy,
  KwExample,
  KwAnnotation,
  KwHole,

  LParen,
  RParen,
  LBrace,
  RBrace,
  LBracket,
  RBracket,
  Comma,
  Colon,
  ColonColon,
  Dot,
  DotDot,
  DotDotEqual,
  Arrow,
  FatArrow,
  Implication,
  Equal,
  EqualEqual,
  NotEqual,
  Less,
  LessEqual,
  Greater,
  GreaterEqual,
  Plus,
  Minus,
  Star,
  Slash,
  Percent,
  PlusPercent,
  MinusPercent,
  StarPercent,
  Bang,
  Tilde,
  Amp,
  Pipe,
  Caret,
  AmpAmp,
  PipePipe,
  Question,
  At,
  Semicolon,
  PlusEqual,
  MinusEqual,
  StarEqual,
  SlashEqual,
  PercentEqual,
  PlusPercentEqual,
  MinusPercentEqual,
  StarPercentEqual,
  AmpEqual,
  PipeEqual,
  CaretEqual,
  ShiftLeft,
  ShiftRight,
  ShiftLeftEqual,
  ShiftRightEqual,
};

[[nodiscard]] std::string_view tokenKindName(TokenKind kind);

struct StringPartToken {
  bool interpolation = false;
  // Decoded text for literal parts; raw expression source for interpolations.
  std::string text;
  std::string format;
  SourceSpan span;
};

struct Token {
  TokenKind kind = TokenKind::EndOfFile;
  SourceSpan span;
  std::string text;
  std::string suffix;
  std::string raw;
  std::variant<std::monostate, std::uint64_t, double, char32_t,
               std::vector<StringPartToken>>
      value;
};

struct LexResult {
  std::vector<Token> tokens;
  std::vector<SyntaxDiagnostic> diagnostics;
};

class Lexer {
public:
  Lexer(std::string file, std::string_view source,
        SourcePosition base = {});

  [[nodiscard]] LexResult lexAll();

private:
  [[nodiscard]] SourcePosition position() const;
  [[nodiscard]] SourceSpan span(SourcePosition begin,
                                SourcePosition end) const;
  [[nodiscard]] char peek(std::size_t offset = 0) const;
  [[nodiscard]] bool startsWith(std::string_view text) const;
  void advanceByte();
  void consumeNewline();
  void addDiagnostic(SyntaxDiagnosticCode code, SourcePosition begin,
                     SourcePosition end, std::string message);
  void emitToken(TokenKind kind, SourcePosition begin,
                 std::string text = {});

  void scanIdentifier();
  void scanNumber();
  void scanString();
  void scanQuote();
  void scanOperator();
  void scanDocComment(TokenKind kind);
  void skipBlockComment();
  [[nodiscard]] bool decodeEscape(char32_t &value);
  [[nodiscard]] bool consumeUtf8Codepoint(char32_t &value);
  void skipQuotedInInterpolation();
  void skipCharInInterpolation();

  std::string file_;
  std::string_view source_;
  std::size_t pos_ = 0;
  std::uint32_t baseOffset_ = 0;
  std::uint32_t line_ = 1;
  std::uint32_t column_ = 1;
  LexResult result_;
};

[[nodiscard]] LexResult
lexSource(const std::string &file, std::string_view source,
          SourcePosition base = {});

} // namespace zeno::stage0::frontend
