#include "lexer.h"

#include <cerrno>
#include <cctype>
#include <cstdlib>
#include <limits>
#include <string>
#include <unordered_map>

namespace zeno::stage0::frontend {
namespace {

bool isIdentStart(char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

bool isIdentContinue(char c) {
  return isIdentStart(c) || (c >= '0' && c <= '9');
}

bool isHexDigit(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
         (c >= 'A' && c <= 'F');
}

int hexValue(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  return c - 'A' + 10;
}

void appendUtf8(std::string &out, char32_t value) {
  if (value <= 0x7F) {
    out.push_back(static_cast<char>(value));
  } else if (value <= 0x7FF) {
    out.push_back(static_cast<char>(0xC0 | (value >> 6)));
    out.push_back(static_cast<char>(0x80 | (value & 0x3F)));
  } else if (value <= 0xFFFF) {
    out.push_back(static_cast<char>(0xE0 | (value >> 12)));
    out.push_back(static_cast<char>(0x80 | ((value >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (value & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (value >> 18)));
    out.push_back(static_cast<char>(0x80 | ((value >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((value >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (value & 0x3F)));
  }
}

std::string trimText(std::string_view text) {
  std::size_t first = 0;
  while (first < text.size() &&
         std::isspace(static_cast<unsigned char>(text[first]))) {
    ++first;
  }
  std::size_t last = text.size();
  while (last > first &&
         std::isspace(static_cast<unsigned char>(text[last - 1]))) {
    --last;
  }
  return std::string(text.substr(first, last - first));
}

void splitInterpolationContent(std::string_view raw, std::string &expression,
                               std::string &format) {
  int depth = 0;
  bool inString = false;
  bool inChar = false;
  for (std::size_t i = 0; i < raw.size(); ++i) {
    const char c = raw[i];
    if (inString) {
      if (c == '\\' && i + 1 < raw.size()) {
        ++i;
      } else if (c == '"') {
        inString = false;
      }
      continue;
    }
    if (inChar) {
      if (c == '\\' && i + 1 < raw.size()) {
        ++i;
      } else if (c == '\'') {
        inChar = false;
      }
      continue;
    }
    if (c == '"') {
      inString = true;
      continue;
    }
    if (c == '\'') {
      inChar = true;
      continue;
    }
    if (c == '(' || c == '[' || c == '{') {
      ++depth;
      continue;
    }
    if (c == ')' || c == ']' || c == '}') {
      if (depth > 0)
        --depth;
      continue;
    }
    if (c == ':' && depth == 0) {
      const bool partOfDoubleColon =
          (i + 1 < raw.size() && raw[i + 1] == ':') ||
          (i > 0 && raw[i - 1] == ':');
      if (partOfDoubleColon)
        continue;
      expression = std::string(raw.substr(0, i));
      format = trimText(raw.substr(i + 1));
      return;
    }
  }
  expression = std::string(raw);
  format.clear();
}

TokenKind keywordKind(std::string_view word) {
  static const std::unordered_map<std::string_view, TokenKind> keywords = {
      {"fun", TokenKind::KwFun},
      {"let", TokenKind::KwLet},
      {"var", TokenKind::KwVar},
      {"const", TokenKind::KwConst},
      {"static", TokenKind::KwStatic},
      {"struct", TokenKind::KwStruct},
      {"enum", TokenKind::KwEnum},
      {"interface", TokenKind::KwInterface},
      {"impl", TokenKind::KwImpl},
      {"type", TokenKind::KwType},
      {"use", TokenKind::KwUse},
      {"pub", TokenKind::KwPub},
      {"pkg", TokenKind::KwPkg},
      {"copy", TokenKind::KwCopy},
      {"dyn", TokenKind::KwDyn},
      {"mut", TokenKind::KwMut},
      {"move", TokenKind::KwMove},
      {"self", TokenKind::KwSelf},
      {"Self", TokenKind::KwSelfType},
      {"if", TokenKind::KwIf},
      {"else", TokenKind::KwElse},
      {"match", TokenKind::KwMatch},
      {"while", TokenKind::KwWhile},
      {"for", TokenKind::KwFor},
      {"in", TokenKind::KwIn},
      {"loop", TokenKind::KwLoop},
      {"break", TokenKind::KwBreak},
      {"continue", TokenKind::KwContinue},
      {"return", TokenKind::KwReturn},
      {"is", TokenKind::KwIs},
      {"as", TokenKind::KwAs},
      {"trust", TokenKind::KwTrust},
      {"extern", TokenKind::KwExtern},
      {"async", TokenKind::KwAsync},
      {"await", TokenKind::KwAwait},
      {"destroy", TokenKind::KwDestroy},
      {"example", TokenKind::KwExample},
      {"annotation", TokenKind::KwAnnotation},
      {"hole", TokenKind::KwHole},
      {"true", TokenKind::TrueLiteral},
      {"false", TokenKind::FalseLiteral},
  };
  const auto it = keywords.find(word);
  return it == keywords.end() ? TokenKind::Identifier : it->second;
}

} // namespace

std::string_view tokenKindName(TokenKind kind) {
  switch (kind) {
  case TokenKind::EndOfFile:
    return "end of file";
  case TokenKind::Newline:
    return "newline";
  case TokenKind::DocComment:
    return "doc comment";
  case TokenKind::ModuleDocComment:
    return "module doc comment";
  case TokenKind::Identifier:
    return "identifier";
  case TokenKind::IntegerLiteral:
    return "integer literal";
  case TokenKind::FloatLiteral:
    return "float literal";
  case TokenKind::StringLiteral:
    return "string literal";
  case TokenKind::CharLiteral:
    return "character literal";
  case TokenKind::TrueLiteral:
    return "'true'";
  case TokenKind::FalseLiteral:
    return "'false'";
  case TokenKind::Label:
    return "label";
  case TokenKind::KwFun:
    return "'fun'";
  case TokenKind::KwLet:
    return "'let'";
  case TokenKind::KwVar:
    return "'var'";
  case TokenKind::KwConst:
    return "'const'";
  case TokenKind::KwStatic:
    return "'static'";
  case TokenKind::KwStruct:
    return "'struct'";
  case TokenKind::KwEnum:
    return "'enum'";
  case TokenKind::KwInterface:
    return "'interface'";
  case TokenKind::KwImpl:
    return "'impl'";
  case TokenKind::KwType:
    return "'type'";
  case TokenKind::KwUse:
    return "'use'";
  case TokenKind::KwPub:
    return "'pub'";
  case TokenKind::KwPkg:
    return "'pkg'";
  case TokenKind::KwCopy:
    return "'copy'";
  case TokenKind::KwDyn:
    return "'dyn'";
  case TokenKind::KwMut:
    return "'mut'";
  case TokenKind::KwMove:
    return "'move'";
  case TokenKind::KwSelf:
    return "'self'";
  case TokenKind::KwSelfType:
    return "'Self'";
  case TokenKind::KwIf:
    return "'if'";
  case TokenKind::KwElse:
    return "'else'";
  case TokenKind::KwMatch:
    return "'match'";
  case TokenKind::KwWhile:
    return "'while'";
  case TokenKind::KwFor:
    return "'for'";
  case TokenKind::KwIn:
    return "'in'";
  case TokenKind::KwLoop:
    return "'loop'";
  case TokenKind::KwBreak:
    return "'break'";
  case TokenKind::KwContinue:
    return "'continue'";
  case TokenKind::KwReturn:
    return "'return'";
  case TokenKind::KwIs:
    return "'is'";
  case TokenKind::KwAs:
    return "'as'";
  case TokenKind::KwTrust:
    return "'trust'";
  case TokenKind::KwExtern:
    return "'extern'";
  case TokenKind::KwAsync:
    return "'async'";
  case TokenKind::KwAwait:
    return "'await'";
  case TokenKind::KwDestroy:
    return "'destroy'";
  case TokenKind::KwExample:
    return "'example'";
  case TokenKind::KwAnnotation:
    return "'annotation'";
  case TokenKind::KwHole:
    return "'hole'";
  case TokenKind::LParen:
    return "'('";
  case TokenKind::RParen:
    return "')'";
  case TokenKind::LBrace:
    return "'{'";
  case TokenKind::RBrace:
    return "'}'";
  case TokenKind::LBracket:
    return "'['";
  case TokenKind::RBracket:
    return "']'";
  case TokenKind::Comma:
    return "','";
  case TokenKind::Colon:
    return "':'";
  case TokenKind::ColonColon:
    return "'::'";
  case TokenKind::Dot:
    return "'.'";
  case TokenKind::DotDot:
    return "'..'";
  case TokenKind::DotDotEqual:
    return "'..='";
  case TokenKind::Arrow:
    return "'->'";
  case TokenKind::FatArrow:
    return "'=>'";
  case TokenKind::Implication:
    return "'==>'";
  case TokenKind::Equal:
    return "'='";
  case TokenKind::EqualEqual:
    return "'=='";
  case TokenKind::NotEqual:
    return "'!='";
  case TokenKind::Less:
    return "'<'";
  case TokenKind::LessEqual:
    return "'<='";
  case TokenKind::Greater:
    return "'>'";
  case TokenKind::GreaterEqual:
    return "'>='";
  case TokenKind::Plus:
    return "'+'";
  case TokenKind::Minus:
    return "'-'";
  case TokenKind::Star:
    return "'*'";
  case TokenKind::Slash:
    return "'/'";
  case TokenKind::Percent:
    return "'%'";
  case TokenKind::PlusPercent:
    return "'+%'";
  case TokenKind::MinusPercent:
    return "'-%'";
  case TokenKind::StarPercent:
    return "'*%'";
  case TokenKind::Bang:
    return "'!'";
  case TokenKind::Tilde:
    return "'~'";
  case TokenKind::Amp:
    return "'&'";
  case TokenKind::Pipe:
    return "'|'";
  case TokenKind::Caret:
    return "'^'";
  case TokenKind::AmpAmp:
    return "'&&'";
  case TokenKind::PipePipe:
    return "'||'";
  case TokenKind::Question:
    return "'?'";
  case TokenKind::At:
    return "'@'";
  case TokenKind::Semicolon:
    return "';'";
  case TokenKind::PlusEqual:
    return "'+='";
  case TokenKind::MinusEqual:
    return "'-='";
  case TokenKind::StarEqual:
    return "'*='";
  case TokenKind::SlashEqual:
    return "'/='";
  case TokenKind::PercentEqual:
    return "'%='";
  case TokenKind::PlusPercentEqual:
    return "'+%='";
  case TokenKind::MinusPercentEqual:
    return "'-%='";
  case TokenKind::StarPercentEqual:
    return "'*%='";
  case TokenKind::AmpEqual:
    return "'&='";
  case TokenKind::PipeEqual:
    return "'|='";
  case TokenKind::CaretEqual:
    return "'^='";
  case TokenKind::ShiftLeft:
    return "'<<'";
  case TokenKind::ShiftRight:
    return "'>>'";
  case TokenKind::ShiftLeftEqual:
    return "'<<='";
  case TokenKind::ShiftRightEqual:
    return "'>>='";
  }
  return "token";
}

Lexer::Lexer(std::string file, std::string_view source, SourcePosition base)
    : file_(std::move(file)), source_(source), baseOffset_(base.offset),
      line_(base.line), column_(base.column) {}

SourcePosition Lexer::position() const {
  return SourcePosition{
      baseOffset_ + static_cast<std::uint32_t>(pos_),
      line_,
      column_,
  };
}

SourceSpan Lexer::span(SourcePosition begin, SourcePosition end) const {
  return SourceSpan{file_, begin, end};
}

char Lexer::peek(std::size_t offset) const {
  if (pos_ + offset >= source_.size())
    return '\0';
  return source_[pos_ + offset];
}

bool Lexer::startsWith(std::string_view text) const {
  return source_.substr(pos_, text.size()) == text;
}

void Lexer::advanceByte() {
  if (pos_ >= source_.size())
    return;
  const char c = source_[pos_++];
  if (c == '\n') {
    ++line_;
    column_ = 1;
  } else {
    ++column_;
  }
}

void Lexer::consumeNewline() {
  if (peek() == '\r') {
    ++pos_;
    if (peek() == '\n')
      ++pos_;
    ++line_;
    column_ = 1;
    return;
  }
  if (peek() == '\n') {
    ++pos_;
    ++line_;
    column_ = 1;
    return;
  }
  advanceByte();
}

void Lexer::addDiagnostic(SyntaxDiagnosticCode code, SourcePosition begin,
                          SourcePosition end, std::string message) {
  result_.diagnostics.push_back(
      SyntaxDiagnostic{code, span(begin, end), std::move(message)});
}

void Lexer::emitToken(TokenKind kind, SourcePosition begin, std::string text) {
  Token token;
  token.kind = kind;
  token.span = span(begin, position());
  token.text = text;
  token.raw = text;
  result_.tokens.push_back(std::move(token));
}

bool Lexer::consumeUtf8Codepoint(char32_t &value) {
  if (pos_ >= source_.size())
    return false;
  const unsigned char b0 = static_cast<unsigned char>(source_[pos_]);
  int length = 0;
  char32_t codepoint = 0;
  if (b0 < 0x80) {
    length = 1;
    codepoint = b0;
  } else if ((b0 & 0xE0) == 0xC0) {
    length = 2;
    codepoint = b0 & 0x1F;
  } else if ((b0 & 0xF0) == 0xE0) {
    length = 3;
    codepoint = b0 & 0x0F;
  } else if ((b0 & 0xF8) == 0xF0) {
    length = 4;
    codepoint = b0 & 0x07;
  } else {
    advanceByte();
    value = 0xFFFD;
    return false;
  }
  if (pos_ + static_cast<std::size_t>(length) > source_.size()) {
    advanceByte();
    value = 0xFFFD;
    return false;
  }
  for (int i = 1; i < length; ++i) {
    const unsigned char b =
        static_cast<unsigned char>(source_[pos_ + static_cast<std::size_t>(i)]);
    if ((b & 0xC0) != 0x80) {
      advanceByte();
      value = 0xFFFD;
      return false;
    }
    codepoint = (codepoint << 6) | (b & 0x3F);
  }
  for (int i = 0; i < length; ++i)
    advanceByte();
  value = codepoint;
  return true;
}

bool Lexer::decodeEscape(char32_t &value) {
  if (pos_ >= source_.size()) {
    addDiagnostic(SyntaxDiagnosticCode::Unclosed, position(), position(),
                  "unterminated escape sequence");
    return false;
  }
  const SourcePosition begin = position();
  const char c = peek();
  switch (c) {
  case 'n':
    value = '\n';
    advanceByte();
    return true;
  case 'r':
    value = '\r';
    advanceByte();
    return true;
  case 't':
    value = '\t';
    advanceByte();
    return true;
  case '0':
    value = 0;
    advanceByte();
    return true;
  case '\\':
    value = '\\';
    advanceByte();
    return true;
  case '"':
    value = '"';
    advanceByte();
    return true;
  case '\'':
    value = '\'';
    advanceByte();
    return true;
  case 'x': {
    advanceByte();
    int count = 0;
    char32_t result = 0;
    while (count < 2 && isHexDigit(peek())) {
      result = result * 16 + static_cast<char32_t>(hexValue(peek()));
      advanceByte();
      ++count;
    }
    if (count == 0) {
      addDiagnostic(SyntaxDiagnosticCode::IllegalSymbol, begin, position(),
                    "\\x escape requires hexadecimal digits");
      value = 0;
      return false;
    }
    value = result;
    return true;
  }
  case 'u': {
    advanceByte();
    if (peek() != '{') {
      addDiagnostic(SyntaxDiagnosticCode::IllegalSymbol, begin, position(),
                    "\\u escape requires '{'");
      value = 0;
      return false;
    }
    advanceByte();
    char32_t result = 0;
    int count = 0;
    bool overflow = false;
    while (pos_ < source_.size() && peek() != '}' && peek() != '\n' &&
           peek() != '\r') {
      if (!isHexDigit(peek())) {
        const SourcePosition badBegin = position();
        advanceByte();
        addDiagnostic(SyntaxDiagnosticCode::IllegalSymbol, badBegin,
                      position(), "invalid hexadecimal digit in \\u escape");
        continue;
      }
      if (count >= 6)
        overflow = true;
      result = result * 16 + static_cast<char32_t>(hexValue(peek()));
      advanceByte();
      ++count;
    }
    if (peek() == '}') {
      advanceByte();
    } else {
      addDiagnostic(SyntaxDiagnosticCode::Unclosed, begin, position(),
                    "unterminated \\u escape");
    }
    if (count == 0) {
      addDiagnostic(SyntaxDiagnosticCode::IllegalSymbol, begin, position(),
                    "\\u escape requires hexadecimal digits");
    }
    if (overflow || result > 0x10FFFF ||
        (result >= 0xD800 && result <= 0xDFFF)) {
      addDiagnostic(SyntaxDiagnosticCode::IllegalSymbol, begin, position(),
                    "invalid Unicode scalar value");
      result = 0xFFFD;
    }
    value = result;
    return true;
  }
  default:
    advanceByte();
    addDiagnostic(SyntaxDiagnosticCode::IllegalSymbol, begin, position(),
                  std::string("unknown escape sequence '\\") + c + "'");
    value = static_cast<unsigned char>(c);
    return false;
  }
}

void Lexer::skipQuotedInInterpolation() {
  advanceByte(); // opening quote
  while (pos_ < source_.size()) {
    const char c = peek();
    if (c == '\\') {
      advanceByte();
      if (pos_ < source_.size()) {
        if (peek() == '\n' || peek() == '\r')
          consumeNewline();
        else
          advanceByte();
      }
      continue;
    }
    if (c == '"') {
      advanceByte();
      return;
    }
    if (c == '\n' || c == '\r') {
      consumeNewline();
      continue;
    }
    advanceByte();
  }
}

void Lexer::skipCharInInterpolation() {
  const std::size_t savedPos = pos_;
  const std::uint32_t savedLine = line_;
  const std::uint32_t savedColumn = column_;
  advanceByte(); // opening quote
  bool closed = false;
  while (pos_ < source_.size() && peek() != '\n' && peek() != '\r') {
    const char c = peek();
    if (c == '\\') {
      advanceByte();
      if (pos_ < source_.size())
        advanceByte();
      continue;
    }
    if (c == '\'') {
      advanceByte();
      closed = true;
      break;
    }
    advanceByte();
  }
  if (!closed) {
    pos_ = savedPos;
    line_ = savedLine;
    column_ = savedColumn;
    advanceByte();
  }
}

void Lexer::scanDocComment(TokenKind kind) {
  const SourcePosition begin = position();
  const std::size_t startPos = pos_;
  advanceByte(); // '/'
  advanceByte(); // '/'
  advanceByte(); // '/' or '!'
  while (pos_ < source_.size() && peek() != '\n' && peek() != '\r')
    advanceByte();
  const std::string_view rawView =
      source_.substr(startPos, pos_ - startPos);
  std::string_view textView = rawView.substr(3);
  if (!textView.empty() && textView.front() == ' ')
    textView.remove_prefix(1);
  Token token;
  token.kind = kind;
  token.span = span(begin, position());
  token.text = std::string(textView);
  token.raw = std::string(rawView);
  result_.tokens.push_back(std::move(token));
}

void Lexer::skipBlockComment() {
  const SourcePosition begin = position();
  advanceByte();
  advanceByte();
  int depth = 1;
  while (pos_ < source_.size() && depth > 0) {
    if (startsWith("/*")) {
      advanceByte();
      advanceByte();
      ++depth;
      continue;
    }
    if (startsWith("*/")) {
      advanceByte();
      advanceByte();
      --depth;
      continue;
    }
    if (peek() == '\n' || peek() == '\r') {
      const SourcePosition newlineBegin = position();
      consumeNewline();
      Token token;
      token.kind = TokenKind::Newline;
      token.span = span(newlineBegin, position());
      token.text = "\n";
      token.raw = "\n";
      result_.tokens.push_back(std::move(token));
      continue;
    }
    advanceByte();
  }
  if (depth > 0) {
    addDiagnostic(SyntaxDiagnosticCode::Unclosed, begin, position(),
                  "unterminated block comment");
  }
}

void Lexer::scanIdentifier() {
  const SourcePosition begin = position();
  std::string word;
  while (pos_ < source_.size() && isIdentContinue(peek())) {
    word.push_back(peek());
    advanceByte();
  }
  Token token;
  token.kind = keywordKind(word);
  token.span = span(begin, position());
  token.text = word;
  token.raw = word;
  result_.tokens.push_back(std::move(token));
}

void Lexer::scanNumber() {
  const SourcePosition begin = position();
  const std::size_t startPos = pos_;
  bool isFloat = false;
  int base = 10;
  std::string digits;

  if (peek() == '0' && (peek(1) == 'x' || peek(1) == 'X')) {
    advanceByte();
    advanceByte();
    base = 16;
    while (pos_ < source_.size() && (isHexDigit(peek()) || peek() == '_')) {
      if (peek() != '_')
        digits.push_back(peek());
      advanceByte();
    }
    if (digits.empty()) {
      addDiagnostic(SyntaxDiagnosticCode::IllegalSymbol, begin, position(),
                    "hexadecimal literal requires at least one digit");
    }
  } else if (peek() == '0' && (peek(1) == 'b' || peek(1) == 'B')) {
    advanceByte();
    advanceByte();
    base = 2;
    while (pos_ < source_.size() &&
           (peek() == '0' || peek() == '1' || peek() == '_')) {
      if (peek() != '_')
        digits.push_back(peek());
      advanceByte();
    }
    if (digits.empty()) {
      addDiagnostic(SyntaxDiagnosticCode::IllegalSymbol, begin, position(),
                    "binary literal requires at least one digit");
    }
  } else {
    while (pos_ < source_.size() &&
           (std::isdigit(static_cast<unsigned char>(peek())) ||
            peek() == '_')) {
      if (peek() != '_')
        digits.push_back(peek());
      advanceByte();
    }
    if (peek() == '.' && peek(1) != '.' &&
        std::isdigit(static_cast<unsigned char>(peek(1)))) {
      isFloat = true;
      digits.push_back('.');
      advanceByte();
      while (pos_ < source_.size() &&
             (std::isdigit(static_cast<unsigned char>(peek())) ||
              peek() == '_')) {
        if (peek() != '_')
          digits.push_back(peek());
        advanceByte();
      }
    }
    if (peek() == 'e' || peek() == 'E') {
      std::size_t look = 1;
      if (peek(look) == '+' || peek(look) == '-')
        ++look;
      if (std::isdigit(static_cast<unsigned char>(peek(look)))) {
        isFloat = true;
        digits.push_back(peek());
        advanceByte();
        if (peek() == '+' || peek() == '-') {
          digits.push_back(peek());
          advanceByte();
        }
        while (pos_ < source_.size() &&
               (std::isdigit(static_cast<unsigned char>(peek())) ||
                peek() == '_')) {
          if (peek() != '_')
            digits.push_back(peek());
          advanceByte();
        }
      }
    }
  }

  std::string suffix;
  if (pos_ < source_.size() && isIdentStart(peek())) {
    const SourcePosition suffixBegin = position();
    while (pos_ < source_.size() && isIdentContinue(peek())) {
      suffix.push_back(peek());
      advanceByte();
    }
    if (!suffix.empty() &&
        !std::islower(static_cast<unsigned char>(suffix[0]))) {
      addDiagnostic(SyntaxDiagnosticCode::IllegalSymbol, suffixBegin,
                    position(), "numeric suffix must be lowercase");
    }
  }

  const std::string raw =
      std::string(source_.substr(startPos, pos_ - startPos));
  Token token;
  token.span = span(begin, position());
  token.text = raw;
  token.raw = raw;
  token.suffix = suffix;

  if (isFloat) {
    errno = 0;
    char *end = nullptr;
    const double value = std::strtod(digits.c_str(), &end);
    if (end == digits.c_str() || (end != nullptr && *end != '\0')) {
      addDiagnostic(SyntaxDiagnosticCode::IllegalSymbol, begin, position(),
                    "invalid floating literal");
    }
    token.kind = TokenKind::FloatLiteral;
    token.value = value;
  } else {
    std::uint64_t value = 0;
    bool overflow = false;
    for (const char c : digits) {
      int digit = 0;
      if (c >= '0' && c <= '9')
        digit = c - '0';
      else if (c >= 'a' && c <= 'f')
        digit = c - 'a' + 10;
      else if (c >= 'A' && c <= 'F')
        digit = c - 'A' + 10;
      else
        continue;
      if (value > (std::numeric_limits<std::uint64_t>::max() -
                   static_cast<std::uint64_t>(digit)) /
                      static_cast<std::uint64_t>(base)) {
        overflow = true;
      } else {
        value = value * static_cast<std::uint64_t>(base) +
                static_cast<std::uint64_t>(digit);
      }
    }
    if (overflow) {
      addDiagnostic(SyntaxDiagnosticCode::IllegalSymbol, begin, position(),
                    "integer literal is too large");
    }
    token.kind = TokenKind::IntegerLiteral;
    token.value = value;
  }
  result_.tokens.push_back(std::move(token));
}

void Lexer::scanQuote() {
  const SourcePosition begin = position();
  const char next = peek(1);
  if (isIdentStart(next)) {
    advanceByte(); // opening quote
    std::string name;
    while (pos_ < source_.size() && isIdentContinue(peek())) {
      name.push_back(peek());
      advanceByte();
    }
    if (peek() == '\'') {
      advanceByte(); // closing quote
      if (name.size() != 1) {
        addDiagnostic(SyntaxDiagnosticCode::IllegalSymbol, begin, position(),
                      "character literal must contain exactly one character");
      }
      Token token;
      token.kind = TokenKind::CharLiteral;
      token.span = span(begin, position());
      token.text = name;
      token.raw = "'" + name + "'";
      token.value = static_cast<char32_t>(
          name.empty() ? 0
                       : static_cast<unsigned char>(name.front()));
      result_.tokens.push_back(std::move(token));
      return;
    }
    Token token;
    token.kind = TokenKind::Label;
    token.span = span(begin, position());
    token.text = name;
    token.raw = "'" + name;
    result_.tokens.push_back(std::move(token));
    return;
  }

  advanceByte(); // opening quote
  char32_t value = 0;
  if (pos_ >= source_.size()) {
    addDiagnostic(SyntaxDiagnosticCode::Unclosed, begin, position(),
                  "unterminated character literal");
  } else if (peek() == '\'') {
    advanceByte();
    addDiagnostic(SyntaxDiagnosticCode::IllegalSymbol, begin, position(),
                  "empty character literal");
  } else if (peek() == '\n' || peek() == '\r') {
    addDiagnostic(SyntaxDiagnosticCode::Unclosed, begin, position(),
                  "unterminated character literal");
  } else if (peek() == '\\') {
    advanceByte();
    static_cast<void>(decodeEscape(value));
    if (peek() == '\'') {
      advanceByte();
    } else {
      addDiagnostic(SyntaxDiagnosticCode::Unclosed, begin, position(),
                    "unterminated character literal");
    }
  } else {
    const SourcePosition charBegin = position();
    if (!consumeUtf8Codepoint(value)) {
      addDiagnostic(SyntaxDiagnosticCode::IllegalSymbol, charBegin, position(),
                    "invalid UTF-8 sequence in character literal");
    }
    if (peek() == '\'') {
      advanceByte();
    } else {
      addDiagnostic(SyntaxDiagnosticCode::Unclosed, begin, position(),
                    "unterminated character literal");
    }
  }
  Token token;
  token.kind = TokenKind::CharLiteral;
  token.span = span(begin, position());
  token.text = std::string(source_.substr(
      begin.offset - baseOffset_,
      static_cast<std::size_t>(position().offset - begin.offset)));
  token.raw = token.text;
  token.value = value;
  result_.tokens.push_back(std::move(token));
}

void Lexer::scanString() {
  const SourcePosition begin = position();
  advanceByte(); // opening quote
  std::vector<StringPartToken> parts;
  std::string buffer;
  SourcePosition chunkStart = position();

  auto flushLiteral = [&](SourcePosition end) {
    if (buffer.empty())
      return;
    StringPartToken part;
    part.interpolation = false;
    part.text = std::move(buffer);
    part.span = span(chunkStart, end);
    parts.push_back(std::move(part));
    buffer.clear();
  };

  bool closed = false;
  while (pos_ < source_.size()) {
    const char c = peek();
    if (c == '"') {
      flushLiteral(position());
      advanceByte();
      closed = true;
      break;
    }
    if (c == '\n' || c == '\r') {
      flushLiteral(position());
      break;
    }
    if (c == '\\') {
      advanceByte();
      if (pos_ >= source_.size())
        break;
      char32_t cp = 0;
      if (decodeEscape(cp))
        appendUtf8(buffer, cp);
      else
        appendUtf8(buffer, cp);
      continue;
    }
    if (c == '{') {
      if (peek(1) == '{') {
        advanceByte();
        advanceByte();
        buffer.push_back('{');
        continue;
      }
      flushLiteral(position());
      advanceByte(); // '{'
      const SourcePosition contentBegin = position();
      const std::size_t contentStartPos = pos_;
      int depth = 1;
      while (pos_ < source_.size() && depth > 0) {
        const char ch = peek();
        if (ch == '"') {
          skipQuotedInInterpolation();
          continue;
        }
        if (ch == '\'') {
          skipCharInInterpolation();
          continue;
        }
        if (ch == '/' && peek(1) == '/') {
          while (pos_ < source_.size() && peek() != '\n' && peek() != '\r')
            advanceByte();
          continue;
        }
        if (ch == '/' && peek(1) == '*') {
          advanceByte();
          advanceByte();
          int commentDepth = 1;
          while (pos_ < source_.size() && commentDepth > 0) {
            if (startsWith("/*")) {
              advanceByte();
              advanceByte();
              ++commentDepth;
            } else if (startsWith("*/")) {
              advanceByte();
              advanceByte();
              --commentDepth;
            } else if (peek() == '\n' || peek() == '\r') {
              consumeNewline();
            } else {
              advanceByte();
            }
          }
          continue;
        }
        if (ch == '{') {
          ++depth;
          advanceByte();
          continue;
        }
        if (ch == '}') {
          --depth;
          if (depth == 0)
            break;
          advanceByte();
          continue;
        }
        if (ch == '\n' || ch == '\r') {
          consumeNewline();
          continue;
        }
        advanceByte();
      }

      const SourcePosition contentEnd = position();
      const std::string rawContent = std::string(
          source_.substr(contentStartPos, pos_ - contentStartPos));
      StringPartToken part;
      part.interpolation = true;
      part.span = span(contentBegin, contentEnd);
      splitInterpolationContent(rawContent, part.text, part.format);
      parts.push_back(std::move(part));

      if (depth != 0) {
        addDiagnostic(SyntaxDiagnosticCode::Unclosed, begin, position(),
                      "unterminated string interpolation");
        break;
      }
      advanceByte(); // closing '}'
      chunkStart = position();
      continue;
    }
    if (c == '}') {
      if (peek(1) == '}') {
        advanceByte();
        advanceByte();
        buffer.push_back('}');
        continue;
      }
      const SourcePosition badBegin = position();
      advanceByte();
      addDiagnostic(SyntaxDiagnosticCode::IllegalSymbol, badBegin, position(),
                    "unmatched '}' in string literal");
      buffer.push_back('}');
      continue;
    }
    buffer.push_back(c);
    advanceByte();
  }
  flushLiteral(position());
  if (!closed) {
    addDiagnostic(SyntaxDiagnosticCode::Unclosed, begin, position(),
                  "unterminated string literal");
  }
  Token token;
  token.kind = TokenKind::StringLiteral;
  token.span = span(begin, position());
  token.raw = std::string(source_.substr(
      begin.offset - baseOffset_,
      static_cast<std::size_t>(position().offset - begin.offset)));
  token.text = token.raw;
  token.value = std::move(parts);
  result_.tokens.push_back(std::move(token));
}

void Lexer::scanOperator() {
  const SourcePosition begin = position();
  auto emitOp = [&](TokenKind kind, std::string_view lexeme) {
    for (std::size_t i = 0; i < lexeme.size(); ++i)
      advanceByte();
    Token token;
    token.kind = kind;
    token.span = span(begin, position());
    token.text = std::string(lexeme);
    token.raw = token.text;
    result_.tokens.push_back(std::move(token));
  };

  const char c = peek();
  auto op = [&](std::string_view lexeme, TokenKind kind) -> bool {
    if (!startsWith(lexeme))
      return false;
    emitOp(kind, lexeme);
    return true;
  };

  bool matched = true;
  switch (c) {
  case '=':
    matched = op("==>", TokenKind::Implication) ||
              op("==", TokenKind::EqualEqual) ||
              op("=>", TokenKind::FatArrow) || op("=", TokenKind::Equal);
    break;
  case '!':
    matched = op("!=", TokenKind::NotEqual) || op("!", TokenKind::Bang);
    break;
  case '<':
    matched = op("<<=", TokenKind::ShiftLeftEqual) ||
              op("<<", TokenKind::ShiftLeft) ||
              op("<=", TokenKind::LessEqual) || op("<", TokenKind::Less);
    break;
  case '>':
    matched = op(">>=", TokenKind::ShiftRightEqual) ||
              op(">>", TokenKind::ShiftRight) ||
              op(">=", TokenKind::GreaterEqual) || op(">", TokenKind::Greater);
    break;
  case '+':
    matched = op("+%=", TokenKind::PlusPercentEqual) ||
              op("+=", TokenKind::PlusEqual) ||
              op("+%", TokenKind::PlusPercent) || op("+", TokenKind::Plus);
    break;
  case '-':
    matched = op("->", TokenKind::Arrow) ||
              op("-%=", TokenKind::MinusPercentEqual) ||
              op("-=", TokenKind::MinusEqual) ||
              op("-%", TokenKind::MinusPercent) || op("-", TokenKind::Minus);
    break;
  case '*':
    matched = op("*%=", TokenKind::StarPercentEqual) ||
              op("*=", TokenKind::StarEqual) ||
              op("*%", TokenKind::StarPercent) || op("*", TokenKind::Star);
    break;
  case '/':
    matched = op("/=", TokenKind::SlashEqual) || op("/", TokenKind::Slash);
    break;
  case '%':
    matched = op("%=", TokenKind::PercentEqual) ||
              op("%", TokenKind::Percent);
    break;
  case '&':
    matched = op("&=", TokenKind::AmpEqual) ||
              op("&&", TokenKind::AmpAmp) || op("&", TokenKind::Amp);
    break;
  case '|':
    matched = op("|=", TokenKind::PipeEqual) ||
              op("||", TokenKind::PipePipe) || op("|", TokenKind::Pipe);
    break;
  case '^':
    matched = op("^=", TokenKind::CaretEqual) || op("^", TokenKind::Caret);
    break;
  case '.':
    matched = op("..=", TokenKind::DotDotEqual) ||
              op("..", TokenKind::DotDot) || op(".", TokenKind::Dot);
    break;
  case ':':
    matched = op("::", TokenKind::ColonColon) || op(":", TokenKind::Colon);
    break;
  case '(':
    matched = op("(", TokenKind::LParen);
    break;
  case ')':
    matched = op(")", TokenKind::RParen);
    break;
  case '{':
    matched = op("{", TokenKind::LBrace);
    break;
  case '}':
    matched = op("}", TokenKind::RBrace);
    break;
  case '[':
    matched = op("[", TokenKind::LBracket);
    break;
  case ']':
    matched = op("]", TokenKind::RBracket);
    break;
  case ',':
    matched = op(",", TokenKind::Comma);
    break;
  case ';':
    matched = op(";", TokenKind::Semicolon);
    break;
  case '?':
    matched = op("?", TokenKind::Question);
    break;
  case '@':
    matched = op("@", TokenKind::At);
    break;
  case '~':
    matched = op("~", TokenKind::Tilde);
    break;
  default:
    matched = false;
    break;
  }
  if (matched)
    return;

  const std::size_t startPos = pos_;
  char32_t cp = 0;
  static_cast<void>(consumeUtf8Codepoint(cp));
  const std::string text =
      std::string(source_.substr(startPos, pos_ - startPos));
  addDiagnostic(SyntaxDiagnosticCode::IllegalSymbol, begin, position(),
                "unexpected character '" + text + "'");
}

LexResult Lexer::lexAll() {
  while (pos_ < source_.size()) {
    const char c = peek();
    if (c == ' ' || c == '\t' || c == '\f' || c == '\v') {
      advanceByte();
      continue;
    }
    if (c == '\n' || c == '\r') {
      const SourcePosition begin = position();
      consumeNewline();
      Token token;
      token.kind = TokenKind::Newline;
      token.span = span(begin, position());
      token.text = "\n";
      token.raw = "\n";
      result_.tokens.push_back(std::move(token));
      continue;
    }
    if (c == '/' && peek(1) == '/') {
      if (peek(2) == '!') {
        scanDocComment(TokenKind::ModuleDocComment);
        continue;
      }
      if (peek(2) == '/' && peek(3) != '/') {
        scanDocComment(TokenKind::DocComment);
        continue;
      }
      while (pos_ < source_.size() && peek() != '\n' && peek() != '\r')
        advanceByte();
      continue;
    }
    if (c == '/' && peek(1) == '*') {
      skipBlockComment();
      continue;
    }
    if (c == '"') {
      scanString();
      continue;
    }
    if (c == '\'') {
      scanQuote();
      continue;
    }
    if (std::isdigit(static_cast<unsigned char>(c))) {
      scanNumber();
      continue;
    }
    if (isIdentStart(c)) {
      scanIdentifier();
      continue;
    }
    scanOperator();
  }
  const SourcePosition eof = position();
  Token token;
  token.kind = TokenKind::EndOfFile;
  token.span = span(eof, eof);
  result_.tokens.push_back(std::move(token));
  return std::move(result_);
}

LexResult lexSource(const std::string &file, std::string_view source,
                    SourcePosition base) {
  Lexer lexer(file, source, base);
  return lexer.lexAll();
}

} // namespace zeno::stage0::frontend
