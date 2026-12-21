#include "manifest.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <string_view>
#include <tuple>
#include <utility>

namespace zeno::stage0 {
namespace {

bool isBareKeyChar(char value) {
  const auto byte = static_cast<unsigned char>(value);
  return std::isalnum(byte) != 0 || value == '_' || value == '-';
}

bool isDigit(char value) { return value >= '0' && value <= '9'; }

bool isHexDigit(char value) {
  return isDigit(value) || (value >= 'a' && value <= 'f') ||
         (value >= 'A' && value <= 'F');
}

void appendUtf8(std::string &out, std::uint32_t codePoint) {
  if (codePoint <= 0x7fU) {
    out.push_back(static_cast<char>(codePoint));
  } else if (codePoint <= 0x7ffU) {
    out.push_back(static_cast<char>(0xc0U | (codePoint >> 6)));
    out.push_back(static_cast<char>(0x80U | (codePoint & 0x3fU)));
  } else if (codePoint <= 0xffffU) {
    out.push_back(static_cast<char>(0xe0U | (codePoint >> 12)));
    out.push_back(static_cast<char>(0x80U | ((codePoint >> 6) & 0x3fU)));
    out.push_back(static_cast<char>(0x80U | (codePoint & 0x3fU)));
  } else {
    out.push_back(static_cast<char>(0xf0U | (codePoint >> 18)));
    out.push_back(static_cast<char>(0x80U | ((codePoint >> 12) & 0x3fU)));
    out.push_back(static_cast<char>(0x80U | ((codePoint >> 6) & 0x3fU)));
    out.push_back(static_cast<char>(0x80U | (codePoint & 0x3fU)));
  }
}

class TomlParser {
public:
  TomlParser(std::string_view text, std::string file, std::string stage,
             std::vector<Diagnostic> &diagnostics)
      : text_(text), file_(std::move(file)), stage_(std::move(stage)),
        diagnostics_(diagnostics) {}

  toml::Document parse() {
    toml::Document document;
    toml::Table root;
    root.name.clear();
    root.isArray = false;
    root.headerSpan = {file_, {0, 1, 1}, {0, 1, 1}};
    root.lastSpan = root.headerSpan;
    document.tables.push_back(std::move(root));
    toml::Table *current = &document.tables.back();
    std::map<std::string, std::size_t> normalTables;
    normalTables.emplace("", 0);
    std::set<std::string> arrayTables;

    while (true) {
      skipWhitespaceAndComments();
      if (atEnd())
        break;
      if (peek() == '[') {
        parseTableHeader(document, current, normalTables, arrayTables);
      } else {
        parseKeyValue(*current);
      }
    }
    return document;
  }

private:
  std::string_view text_;
  std::string file_;
  std::string stage_;
  std::vector<Diagnostic> &diagnostics_;
  std::size_t position_ = 0;
  std::uint32_t line_ = 1;
  std::uint32_t column_ = 1;

  bool atEnd() const { return position_ >= text_.size(); }
  char peek(std::size_t ahead = 0) const {
    return position_ + ahead < text_.size() ? text_[position_ + ahead] : '\0';
  }
  TextPosition currentPosition() const {
    return {static_cast<std::uint32_t>(position_), line_, column_};
  }
  void advance() {
    if (atEnd())
      return;
    const char value = text_[position_++];
    if (value == '\n') {
      ++line_;
      column_ = 1;
    } else {
      ++column_;
    }
  }
  TextSpan spanFrom(TextPosition start) const {
    return {file_, start, currentPosition()};
  }
  void error(std::string message, TextPosition start) {
    error(std::move(message), start, currentPosition());
  }
  void error(std::string message, TextPosition start, TextPosition end) {
    diagnostics_.push_back(makeError("E1001", std::move(message), stage_,
                                     "toml", {file_, start, end}));
  }

  void skipInlineWhitespace() {
    while (!atEnd() &&
           (peek() == ' ' || peek() == '\t' || peek() == '\r')) {
      advance();
    }
  }
  void skipComment() {
    while (!atEnd() && peek() != '\n')
      advance();
  }
  void skipWhitespaceAndComments() {
    while (!atEnd()) {
      const char value = peek();
      if (value == ' ' || value == '\t' || value == '\r' || value == '\n') {
        advance();
        continue;
      }
      if (value == '#') {
        skipComment();
        continue;
      }
      break;
    }
  }
  void recoverToNextLine() {
    while (!atEnd() && peek() != '\n')
      advance();
    if (!atEnd() && peek() == '\n')
      advance();
  }

  bool startsWithWord(std::string_view word) const {
    if (position_ + word.size() > text_.size())
      return false;
    if (text_.substr(position_, word.size()) != word)
      return false;
    if (position_ + word.size() == text_.size())
      return true;
    const char next = text_[position_ + word.size()];
    return !isBareKeyChar(next) && next != '.';
  }

  std::string parseKey(TextSpan *spanOut) {
    const TextPosition start = currentPosition();
    std::string key;
    if (peek() == '"' || peek() == '\'') {
      toml::Value stringValue = parseString();
      key = std::move(stringValue.stringValue);
      if (spanOut)
        *spanOut = stringValue.span;
      return key;
    }
    while (!atEnd() && isBareKeyChar(peek())) {
      key.push_back(peek());
      advance();
    }
    if (key.empty()) {
      error("expected key", start);
      if (spanOut)
        *spanOut = spanFrom(start);
      return key;
    }
    if (spanOut)
      *spanOut = spanFrom(start);
    return key;
  }

  std::string parseTableName() {
    std::string name = parseKey(nullptr);
    while (!atEnd()) {
      const std::size_t saved = position_;
      const auto savedLine = line_;
      const auto savedColumn = column_;
      skipInlineWhitespace();
      if (peek() != '.') {
        position_ = saved;
        line_ = savedLine;
        column_ = savedColumn;
        break;
      }
      advance();
      skipInlineWhitespace();
      const std::string segment = parseKey(nullptr);
      if (segment.empty())
        break;
      name += '.';
      name += segment;
    }
    return name;
  }

  void parseTableHeader(toml::Document &document, toml::Table *&current,
                        std::map<std::string, std::size_t> &normalTables,
                        std::set<std::string> &arrayTables) {
    const TextPosition start = currentPosition();
    advance(); // '['
    bool isArray = false;
    if (peek() == '[') {
      isArray = true;
      advance();
    }
    skipInlineWhitespace();
    std::string name = parseTableName();
    skipInlineWhitespace();
    if (name.empty() || peek() != ']') {
      error("malformed table header", start);
      recoverToNextLine();
      return;
    }
    advance();
    if (isArray) {
      if (peek() != ']') {
        error("malformed array table header", start);
        recoverToNextLine();
        return;
      }
      advance();
    }
    skipInlineWhitespace();
    if (peek() == '#')
      skipComment();
    if (!atEnd() && peek() != '\n') {
      error("unexpected characters after table header", currentPosition());
      recoverToNextLine();
    }
    if (!atEnd() && peek() == '\n')
      advance();

    const TextSpan headerSpan = spanFrom(start);
    if (!isArray) {
      const auto found = normalTables.find(name);
      if (found != normalTables.end()) {
        if (!name.empty())
          error("duplicate table '" + name + "'", start);
        current = &document.tables[found->second];
        return;
      }
      if (arrayTables.contains(name))
        error("table '" + name + "' cannot be both array and normal", start);
      toml::Table table;
      table.name = name;
      table.isArray = false;
      table.headerSpan = headerSpan;
      table.lastSpan = headerSpan;
      document.tables.push_back(std::move(table));
      normalTables.emplace(name, document.tables.size() - 1);
      current = &document.tables.back();
      return;
    }

    if (normalTables.contains(name))
      error("table '" + name + "' cannot be both normal and array", start);
    arrayTables.insert(name);
    toml::Table table;
    table.name = name;
    table.isArray = true;
    table.headerSpan = headerSpan;
    table.lastSpan = headerSpan;
    document.tables.push_back(std::move(table));
    current = &document.tables.back();
  }

  void parseKeyValue(toml::Table &table) {
    const TextPosition start = currentPosition();
    TextSpan keySpan;
    std::string key = parseKey(&keySpan);
    if (key.empty()) {
      recoverToNextLine();
      return;
    }
    skipInlineWhitespace();
    if (peek() != '=') {
      error("expected '=' after key '" + key + "'", start);
      recoverToNextLine();
      return;
    }
    advance();
    skipInlineWhitespace();
    if (atEnd() || peek() == '\n' || peek() == '#') {
      error("expected value for key '" + key + "'", start);
      recoverToNextLine();
      return;
    }
    toml::Value value = parseValue();
    const TextSpan entrySpan{file_, start, value.span.end};
    skipInlineWhitespace();
    if (peek() == '#')
      skipComment();
    if (!atEnd() && peek() != '\n') {
      error("unexpected characters after value for key '" + key + "'",
            currentPosition());
      recoverToNextLine();
    }
    if (!atEnd() && peek() == '\n')
      advance();

    const bool duplicate = std::any_of(
        table.entries.begin(), table.entries.end(),
        [&](const toml::Entry &entry) { return entry.key == key; });
    if (duplicate) {
      diagnostics_.push_back(makeError(
          "E1001", "duplicate key '" + key + "'", stage_, "toml",
          {file_, keySpan.begin, value.span.end}));
      return;
    }
    table.entries.push_back(
        {key, keySpan, entrySpan, std::move(value)});
    table.lastSpan = entrySpan;
  }

  toml::Value parseString() {
    const TextPosition start = currentPosition();
    const char quote = peek();
    advance();
    std::string value;
    toml::Value result;
    result.kind = toml::Value::Kind::String;
    if (quote == '\'') {
      while (!atEnd() && peek() != '\'' && peek() != '\n') {
        value.push_back(peek());
        advance();
      }
      if (!atEnd() && peek() == '\'') {
        advance();
      } else {
        error("unterminated literal string", start);
      }
    } else {
      while (!atEnd() && peek() != '"' && peek() != '\n') {
        const char current = peek();
        if (current != '\\') {
          value.push_back(current);
          advance();
          continue;
        }
        advance();
        if (atEnd()) {
          error("unterminated string escape", start);
          break;
        }
        const char escaped = peek();
        advance();
        switch (escaped) {
        case 'b':
          value.push_back('\b');
          break;
        case 't':
          value.push_back('\t');
          break;
        case 'n':
          value.push_back('\n');
          break;
        case 'f':
          value.push_back('\f');
          break;
        case 'r':
          value.push_back('\r');
          break;
        case '"':
          value.push_back('"');
          break;
        case '\\':
          value.push_back('\\');
          break;
        case 'u':
        case 'U': {
          const std::size_t digits = escaped == 'u' ? 4 : 8;
          std::uint32_t codePoint = 0;
          bool valid = true;
          for (std::size_t index = 0; index < digits; ++index) {
            if (atEnd() || !isHexDigit(peek())) {
              valid = false;
              break;
            }
            const char digit = peek();
            advance();
            codePoint *= 16;
            if (digit >= '0' && digit <= '9')
              codePoint += static_cast<std::uint32_t>(digit - '0');
            else if (digit >= 'a' && digit <= 'f')
              codePoint += static_cast<std::uint32_t>(digit - 'a' + 10);
            else
              codePoint += static_cast<std::uint32_t>(digit - 'A' + 10);
          }
          if (!valid) {
            error("invalid unicode escape in string",
                  currentPosition());
          } else {
            appendUtf8(value, codePoint);
          }
          break;
        }
        default:
          error("invalid escape sequence in string", currentPosition());
          value.push_back(escaped);
          break;
        }
      }
      if (!atEnd() && peek() == '"') {
        advance();
      } else if (!atEnd() && peek() == '\n') {
        error("unterminated string", start);
      } else if (atEnd()) {
        error("unterminated string", start);
      }
    }
    result.stringValue = std::move(value);
    result.span = spanFrom(start);
    return result;
  }

  toml::Value parseInteger() {
    const TextPosition start = currentPosition();
    bool negative = false;
    if (peek() == '+' || peek() == '-') {
      negative = peek() == '-';
      advance();
    }
    std::uint64_t value = 0;
    bool overflow = false;
    bool digits = false;
    while (!atEnd() && (isDigit(peek()) || peek() == '_')) {
      if (peek() == '_') {
        advance();
        continue;
      }
      digits = true;
      const std::uint64_t digit = static_cast<std::uint64_t>(peek() - '0');
      if (value > (UINT64_MAX - digit) / 10) {
        overflow = true;
      } else {
        value = value * 10 + digit;
      }
      advance();
    }
    toml::Value result;
    result.kind = toml::Value::Kind::Integer;
    if (!digits || overflow) {
      error("invalid integer literal", start);
    } else {
      if (negative) {
        if (value > (1ULL << 63)) {
          error("integer literal out of range", start);
        } else if (value == (1ULL << 63)) {
          result.integerValue = INT64_MIN;
        } else {
          result.integerValue = -static_cast<std::int64_t>(value);
        }
      } else {
        if (value > static_cast<std::uint64_t>(INT64_MAX))
          error("integer literal out of range", start);
        else
          result.integerValue = static_cast<std::int64_t>(value);
      }
    }
    result.span = spanFrom(start);
    return result;
  }

  toml::Value parseArray() {
    const TextPosition start = currentPosition();
    toml::Value result;
    result.kind = toml::Value::Kind::Array;
    advance(); // '['
    while (true) {
      skipWhitespaceAndComments();
      if (atEnd()) {
        error("unterminated array", start);
        break;
      }
      if (peek() == ']') {
        advance();
        break;
      }
      result.array.push_back(parseValue());
      skipWhitespaceAndComments();
      if (atEnd()) {
        error("unterminated array", start);
        break;
      }
      if (peek() == ',') {
        advance();
        continue;
      }
      if (peek() == ']') {
        advance();
        break;
      }
      error("expected ',' or ']' in array", currentPosition());
      while (!atEnd() && peek() != ']')
        advance();
      if (peek() == ']')
        advance();
      break;
    }
    result.span = spanFrom(start);
    return result;
  }

  toml::Value parseInlineTable() {
    const TextPosition start = currentPosition();
    toml::Value result;
    result.kind = toml::Value::Kind::InlineTable;
    advance(); // '{'
    std::set<std::string> keys;
    while (true) {
      skipInlineWhitespace();
      if (atEnd() || peek() == '\n') {
        error("unterminated inline table", start);
        break;
      }
      if (peek() == '}') {
        advance();
        break;
      }
      TextSpan keySpan;
      const std::string key = parseKey(&keySpan);
      if (key.empty()) {
        recoverToInlineEnd();
        break;
      }
      skipInlineWhitespace();
      if (peek() != '=') {
        error("expected '=' in inline table", keySpan.begin);
        recoverToInlineEnd();
        break;
      }
      advance();
      skipInlineWhitespace();
      if (atEnd() || peek() == '\n' || peek() == '}' || peek() == ',') {
        error("expected value for inline table key '" + key + "'",
              keySpan.begin);
        recoverToInlineEnd();
        break;
      }
      toml::Value fieldValue = parseValue();
      const TextSpan fieldSpan{file_, keySpan.begin, fieldValue.span.end};
      if (!keys.insert(key).second) {
        diagnostics_.push_back(makeError(
            "E1001", "duplicate key '" + key + "' in inline table",
            stage_, "toml", fieldSpan));
      } else {
        result.inlineTable.push_back(
            {key, keySpan, fieldSpan,
             std::make_shared<toml::Value>(std::move(fieldValue))});
      }
      skipInlineWhitespace();
      if (peek() == ',') {
        advance();
        continue;
      }
      if (peek() == '}') {
        advance();
        break;
      }
      if (atEnd() || peek() == '\n') {
        error("unterminated inline table", start);
        break;
      }
      error("expected ',' or '}' in inline table", currentPosition());
      recoverToInlineEnd();
      break;
    }
    result.span = spanFrom(start);
    return result;
  }

  void recoverToInlineEnd() {
    while (!atEnd() && peek() != '}' && peek() != '\n')
      advance();
    if (peek() == '}')
      advance();
    else if (peek() == '\n')
      recoverToNextLine();
  }

  toml::Value parseValue() {
    const TextPosition start = currentPosition();
    if (atEnd()) {
      error("expected value", start);
      toml::Value result;
      result.span = spanFrom(start);
      return result;
    }
    const char current = peek();
    if (current == '"' || current == '\'')
      return parseString();
    if (current == '{')
      return parseInlineTable();
    if (current == '[')
      return parseArray();
    if (startsWithWord("true") || startsWithWord("false")) {
      const bool value = current == 't';
      const std::size_t length = value ? 4 : 5;
      for (std::size_t index = 0; index < length; ++index)
        advance();
      toml::Value result;
      result.kind = toml::Value::Kind::Boolean;
      result.booleanValue = value;
      result.span = spanFrom(start);
      return result;
    }
    if (current == '-' || current == '+' || isDigit(current))
      return parseInteger();

    error("expected TOML value", start);
    while (!atEnd() && peek() != '\n' && peek() != ',' && peek() != '}' &&
           peek() != ']' && peek() != '#') {
      advance();
    }
    if (currentPosition() == start && !atEnd())
      advance();
    toml::Value result;
    result.kind = toml::Value::Kind::String;
    result.span = spanFrom(start);
    return result;
  }
};

TextSpan zeroSpan(std::string file) {
  return {std::move(file), {0, 1, 1}, {0, 1, 1}};
}

TextSpan sectionAnchor(const toml::Table *table, TextSpan fallback) {
  if (table == nullptr)
    return fallback;
  if (!table->entries.empty())
    return table->lastSpan;
  return table->headerSpan;
}

TextSpan entrySpanOr(const toml::Table *table, std::string_view key,
                     TextSpan fallback) {
  if (table != nullptr) {
    if (const auto *entry = toml::findEntry(*table, key))
      return entry->span;
  }
  return fallback;
}

bool readStringEntry(const toml::Entry &entry, std::vector<Diagnostic> &diags,
                     std::string *out) {
  if (entry.value.kind != toml::Value::Kind::String) {
    diags.push_back(makeError(
        "E1001", "field '" + entry.key + "' must be a string", "manifest",
        "manifest", entry.span));
    return false;
  }
  *out = entry.value.stringValue;
  return true;
}

bool readBoolEntry(const toml::Entry &entry, std::vector<Diagnostic> &diags,
                   bool *out) {
  if (entry.value.kind != toml::Value::Kind::Boolean) {
    diags.push_back(makeError(
        "E1001", "field '" + entry.key + "' must be a boolean", "manifest",
        "manifest", entry.span));
    return false;
  }
  *out = entry.value.booleanValue;
  return true;
}

void rejectUnknownFields(const toml::Table &table,
                         const std::set<std::string_view> &allowed,
                         std::vector<Diagnostic> &diags) {
  for (const auto &entry : table.entries) {
    if (allowed.contains(entry.key))
      continue;
    diags.push_back(makeError("E1001", "unknown field '" + entry.key + "'",
                              "manifest", "manifest", entry.span));
  }
}

bool supportedTargetTriple(std::string_view triple) {
  return triple == "x86_64-unknown-linux-gnu" ||
         triple == "aarch64-apple-darwin";
}

std::string defaultHostTriple() {
#if defined(__aarch64__) && defined(__APPLE__)
  return "aarch64-apple-darwin";
#else
  return "x86_64-unknown-linux-gnu";
#endif
}

bool isFixedGitRev(std::string_view rev) {
  if (rev.size() < 7 || rev.size() > 64)
    return false;
  return std::all_of(rev.begin(), rev.end(),
                     [](char value) { return isHexDigit(value); });
}

std::string escapeJson(std::string_view value) {
  std::string out;
  out.reserve(value.size());
  for (const unsigned char byte : value) {
    switch (byte) {
    case '"':
      out += "\\\"";
      break;
    case '\\':
      out += "\\\\";
      break;
    case '\b':
      out += "\\b";
      break;
    case '\f':
      out += "\\f";
      break;
    case '\n':
      out += "\\n";
      break;
    case '\r':
      out += "\\r";
      break;
    case '\t':
      out += "\\t";
      break;
    default:
      if (byte < 0x20U) {
        static constexpr char hex[] = "0123456789abcdef";
        out += "\\u00";
        out.push_back(hex[(byte >> 4) & 0xfU]);
        out.push_back(hex[byte & 0xfU]);
      } else {
        out.push_back(static_cast<char>(byte));
      }
      break;
    }
  }
  return out;
}

void appendSpanJson(std::ostringstream &out, const TextSpan &span) {
  out << "{\"file\":\"" << escapeJson(span.file) << "\",\"startByte\":"
      << span.begin.byte << ",\"endByte\":" << span.end.byte
      << ",\"startLine\":" << span.begin.line
      << ",\"startColumn\":" << span.begin.column
      << ",\"endLine\":" << span.end.line
      << ",\"endColumn\":" << span.end.column << '}';
}

} // namespace

Diagnostic makeError(std::string code, std::string message, std::string stage,
                     std::string category, TextSpan span, std::string package) {
  Diagnostic diagnostic;
  diagnostic.code = std::move(code);
  diagnostic.message = std::move(message);
  diagnostic.stage = std::move(stage);
  diagnostic.category = std::move(category);
  diagnostic.primarySpan = std::move(span);
  diagnostic.package = std::move(package);
  return diagnostic;
}

std::string diagnosticToJson(const Diagnostic &diagnostic) {
  std::ostringstream out;
  out << "{\"schemaVersion\":1,\"severity\":\""
      << escapeJson(diagnostic.severity) << "\",\"code\":\""
      << escapeJson(diagnostic.code) << "\",\"message\":\""
      << escapeJson(diagnostic.message) << "\",\"stage\":\""
      << escapeJson(diagnostic.stage) << "\",\"category\":\""
      << escapeJson(diagnostic.category) << "\",\"primarySpan\":";
  appendSpanJson(out, diagnostic.primarySpan);
  out << ",\"labels\":[";
  for (std::size_t index = 0; index < diagnostic.labels.size(); ++index) {
    if (index != 0)
      out << ',';
    out << "{\"span\":";
    appendSpanJson(out, diagnostic.labels[index].span);
    out << ",\"message\":\"" << escapeJson(diagnostic.labels[index].message)
        << "\"}";
  }
  out << "],\"notes\":[";
  for (std::size_t index = 0; index < diagnostic.notes.size(); ++index) {
    if (index != 0)
      out << ',';
    out << '"' << escapeJson(diagnostic.notes[index]) << '"';
  }
  out << "],\"help\":[";
  for (std::size_t index = 0; index < diagnostic.help.size(); ++index) {
    if (index != 0)
      out << ',';
    out << '"' << escapeJson(diagnostic.help[index]) << '"';
  }
  out << "],\"isStaged\":" << (diagnostic.isStaged ? "true" : "false");
  if (diagnostic.isStaged && !diagnostic.feature.empty())
    out << ",\"feature\":\"" << escapeJson(diagnostic.feature) << '"';
  out << '}';
  return out.str();
}

std::string diagnosticToText(const Diagnostic &diagnostic) {
  std::ostringstream out;
  const auto &span = diagnostic.primarySpan;
  out << (span.file.empty() ? "<unknown>" : span.file) << ':'
      << span.begin.line << ':' << span.begin.column << ": "
      << diagnostic.severity << '[' << diagnostic.code << "]: "
      << diagnostic.message;
  if (diagnostic.isStaged) {
    out << " [staged";
    if (!diagnostic.feature.empty())
      out << ": " << diagnostic.feature;
    out << ']';
  }
  for (const auto &label : diagnostic.labels) {
    out << '\n'
        << (label.span.file.empty() ? "<unknown>" : label.span.file) << ':'
        << label.span.begin.line << ':' << label.span.begin.column
        << ": note: " << label.message;
  }
  for (const auto &note : diagnostic.notes)
    out << "\n  note: " << note;
  for (const auto &help : diagnostic.help)
    out << "\n  help: " << help;
  return out.str();
}

void sortDiagnostics(std::vector<Diagnostic> &diagnostics) {
  std::stable_sort(
      diagnostics.begin(), diagnostics.end(),
      [](const Diagnostic &left, const Diagnostic &right) {
        return std::tie(left.package, left.primarySpan.file,
                        left.primarySpan.begin.byte, left.code,
                        left.primarySpan.begin.line,
                        left.primarySpan.begin.column,
                        left.primarySpan.end.byte, left.severity,
                        left.message) <
               std::tie(right.package, right.primarySpan.file,
                        right.primarySpan.begin.byte, right.code,
                        right.primarySpan.begin.line,
                        right.primarySpan.begin.column,
                        right.primarySpan.end.byte, right.severity,
                        right.message);
      });
}

bool hasErrorDiagnostic(const std::vector<Diagnostic> &diagnostics) {
  return std::any_of(diagnostics.begin(), diagnostics.end(),
                     [](const Diagnostic &diagnostic) {
                       return diagnostic.severity == "error";
                     });
}

namespace toml {

Document parseToml(std::string_view text, std::string file, std::string stage,
                   std::vector<Diagnostic> &diagnostics) {
  TomlParser parser(text, std::move(file), std::move(stage), diagnostics);
  return parser.parse();
}

const Entry *findEntry(const Table &table, std::string_view key) {
  for (const auto &entry : table.entries) {
    if (entry.key == key)
      return &entry;
  }
  return nullptr;
}

const Table *findTable(const Document &document, std::string_view name) {
  for (const auto &table : document.tables) {
    if (!table.isArray && table.name == name)
      return &table;
  }
  return nullptr;
}

std::vector<const Table *> findArrayTables(const Document &document,
                                           std::string_view name) {
  std::vector<const Table *> tables;
  for (const auto &table : document.tables) {
    if (table.isArray && table.name == name)
      tables.push_back(&table);
  }
  return tables;
}

} // namespace toml

bool isLegalLowerCamelIdentifier(std::string_view value) {
  if (value.empty())
    return false;
  if (value.front() < 'a' || value.front() > 'z')
    return false;
  return std::all_of(value.begin() + 1, value.end(), [](char character) {
    return (character >= 'a' && character <= 'z') ||
           (character >= 'A' && character <= 'Z') ||
           (character >= '0' && character <= '9');
  });
}

bool isAbsoluteDependencyPath(std::string_view value) {
  if (value.empty())
    return false;
  if (value.front() == '/' || value.front() == '\\')
    return true;
  if (value.size() >= 2 && value[0] == '~' &&
      (value[1] == '/' || value[1] == '\\'))
    return true;
  if (value.size() >= 3 && std::isalpha(static_cast<unsigned char>(value[0])) &&
      value[1] == ':' && (value[2] == '/' || value[2] == '\\')) {
    return true;
  }
  return false;
}

bool isExactDependencyVersion(std::string_view value) {
  if (value.empty())
    return false;
  std::size_t index = 0;
  for (int component = 0; component < 3; ++component) {
    const std::size_t start = index;
    while (index < value.size() && isDigit(value[index]))
      ++index;
    if (index == start)
      return false;
    if (component != 2) {
      if (index >= value.size() || value[index] != '.')
        return false;
      ++index;
    }
  }
  if (index == value.size())
    return true;
  if (value[index] != '-' && value[index] != '+')
    return false;
  ++index;
  if (index == value.size())
    return false;
  return std::all_of(value.begin() + static_cast<std::ptrdiff_t>(index),
                     value.end(), [](char character) {
                       return std::isalnum(static_cast<unsigned char>(character)) ||
                              character == '.' || character == '-';
                     });
}

std::string_view profileName(TargetProfile profile) {
  switch (profile) {
  case TargetProfile::Hosted:
    return "hosted";
  case TargetProfile::Freestanding:
    return "freestanding";
  case TargetProfile::Kernel:
    return "kernel";
  case TargetProfile::Embedded:
    return "embedded";
  }
  return "hosted";
}

std::string_view packageKindName(PackageKind kind) {
  return kind == PackageKind::Application ? "application" : "library";
}

std::string_view panicStrategyName(PanicStrategy strategy) {
  switch (strategy) {
  case PanicStrategy::Abort:
    return "abort";
  case PanicStrategy::Trap:
    return "trap";
  case PanicStrategy::Handler:
    return "handler";
  case PanicStrategy::Unwind:
    return "unwind";
  }
  return "abort";
}

std::string_view oomStrategyName(OomStrategy strategy) {
  switch (strategy) {
  case OomStrategy::Abort:
    return "abort";
  case OomStrategy::Trap:
    return "trap";
  case OomStrategy::Handler:
    return "handler";
  case OomStrategy::Panic:
    return "panic";
  }
  return "abort";
}

ManifestParseResult parseManifestText(std::string_view text, std::string file) {
  ManifestParseResult result;
  std::vector<Diagnostic> diagnostics;
  toml::Document document =
      toml::parseToml(text, file, "manifest", diagnostics);

  Manifest manifest;
  manifest.file = file;
  manifest.target.triple = defaultHostTriple();

  const toml::Table *targetTable = nullptr;
  const toml::Table *allocatorTable = nullptr;
  const toml::Table *panicTable = nullptr;
  const toml::Table *oomTable = nullptr;
  const toml::Table *trustTable = nullptr;
  const TextSpan manifestStart = zeroSpan(file);

  // Reject root-level keys in a manifest.
  if (!document.tables.empty()) {
    for (const auto &entry : document.tables.front().entries) {
      diagnostics.push_back(makeError(
          "E1001", "unknown field '" + entry.key + "'", "manifest",
          "manifest", entry.span));
    }
  }

  for (std::size_t index = 1; index < document.tables.size(); ++index) {
    const toml::Table &table = document.tables[index];
    if (table.isArray) {
      diagnostics.push_back(makeError(
          "E1001",
          "manifest section '" + table.name + "' must not be an array of tables",
          "manifest", "manifest", table.headerSpan));
      continue;
    }
    if (table.name == "package") {
      manifest.hasPackageSection = true;
      rejectUnknownFields(table, {"name", "version", "kind", "entry"},
                          diagnostics);
      bool namePresent = false;
      for (const auto &entry : table.entries) {
        if (entry.key == "name") {
          namePresent = true;
          std::string value;
          if (readStringEntry(entry, diagnostics, &value)) {
            if (!isLegalLowerCamelIdentifier(value)) {
              diagnostics.push_back(makeError(
                  "E1003",
                  "package.name must be a legal Zeno identifier", "manifest",
                  "package", entry.span));
            } else {
              manifest.package.name = value;
              manifest.package.hasName = true;
            }
          }
        } else if (entry.key == "version") {
          std::string value;
          if (readStringEntry(entry, diagnostics, &value)) {
            manifest.package.version = value;
            manifest.package.hasVersion = true;
          }
        } else if (entry.key == "kind") {
          std::string value;
          if (readStringEntry(entry, diagnostics, &value)) {
            if (value == "application") {
              manifest.package.kind = PackageKind::Application;
            } else if (value == "library") {
              manifest.package.kind = PackageKind::Library;
            } else {
              diagnostics.push_back(makeError(
                  "E1002", "package.kind must be application or library",
                  "manifest", "config", entry.span));
            }
          }
        } else if (entry.key == "entry") {
          std::string value;
          if (readStringEntry(entry, diagnostics, &value)) {
            manifest.package.entry = value;
            manifest.package.entrySpecified = true;
          }
        }
      }
      if (!namePresent) {
        diagnostics.push_back(makeError("E1003", "package.name is required",
                                        "manifest", "package",
                                        sectionAnchor(&table, manifestStart)));
      }
      if (manifest.package.entrySpecified &&
          manifest.package.kind == PackageKind::Library) {
        diagnostics.push_back(makeError(
            "E1003", "library packages cannot declare package.entry",
            "manifest", "package",
            entrySpanOr(&table, "entry",
                        sectionAnchor(&table, manifestStart))));
      }
      continue;
    }
    if (table.name == "target") {
      targetTable = &table;
      rejectUnknownFields(table, {"triple", "profile", "cpu", "features"},
                          diagnostics);
      for (const auto &entry : table.entries) {
        if (entry.key == "triple") {
          std::string value;
          if (readStringEntry(entry, diagnostics, &value)) {
            manifest.target.tripleSpecified = true;
            if (!supportedTargetTriple(value)) {
              diagnostics.push_back(makeError(
                  "E1002", "unsupported target triple '" + value + "'",
                  "manifest", "config", entry.span));
            } else {
              manifest.target.triple = value;
            }
          }
        } else if (entry.key == "profile") {
          std::string value;
          if (readStringEntry(entry, diagnostics, &value)) {
            manifest.target.profileSpecified = true;
            if (value == "hosted") {
              manifest.target.profile = TargetProfile::Hosted;
            } else if (value == "freestanding") {
              manifest.target.profile = TargetProfile::Freestanding;
            } else if (value == "kernel") {
              manifest.target.profile = TargetProfile::Kernel;
            } else if (value == "embedded") {
              manifest.target.profile = TargetProfile::Embedded;
            } else {
              manifest.target.profileValid = false;
              diagnostics.push_back(makeError(
                  "E1002", "unknown target profile '" + value + "'",
                  "manifest", "config", entry.span));
            }
          }
        } else if (entry.key == "cpu") {
          std::string value;
          if (readStringEntry(entry, diagnostics, &value))
            manifest.target.cpu = std::move(value);
        } else if (entry.key == "features") {
          if (entry.value.kind != toml::Value::Kind::Array) {
            diagnostics.push_back(makeError(
                "E1001", "field 'features' must be an array of strings",
                "manifest", "manifest", entry.span));
            continue;
          }
          for (const auto &item : entry.value.array) {
            if (item.kind != toml::Value::Kind::String) {
              diagnostics.push_back(makeError(
                  "E1001", "target.features entries must be strings",
                  "manifest", "manifest", item.span));
              continue;
            }
            manifest.target.features.push_back(item.stringValue);
          }
        }
      }
      continue;
    }
    if (table.name == "allocator") {
      allocatorTable = &table;
      rejectUnknownFields(table, {"default", "symbol"}, diagnostics);
      for (const auto &entry : table.entries) {
        if (entry.key == "default") {
          bool value = false;
          if (readBoolEntry(entry, diagnostics, &value)) {
            manifest.allocator.defaultEnabled = value;
            manifest.allocator.defaultSpecified = true;
          }
        } else if (entry.key == "symbol") {
          std::string value;
          if (readStringEntry(entry, diagnostics, &value)) {
            manifest.allocator.symbol = std::move(value);
            manifest.allocator.hasSymbol = !manifest.allocator.symbol.empty();
          }
        }
      }
      continue;
    }
    if (table.name == "panic") {
      panicTable = &table;
      rejectUnknownFields(table, {"strategy", "stack", "handler"},
                          diagnostics);
      for (const auto &entry : table.entries) {
        if (entry.key == "strategy") {
          std::string value;
          if (readStringEntry(entry, diagnostics, &value)) {
            manifest.panic.strategySpecified = true;
            if (value == "abort") {
              manifest.panic.strategy = PanicStrategy::Abort;
            } else if (value == "trap") {
              manifest.panic.strategy = PanicStrategy::Trap;
            } else if (value == "handler") {
              manifest.panic.strategy = PanicStrategy::Handler;
            } else if (value == "unwind") {
              manifest.panic.strategy = PanicStrategy::Unwind;
              Diagnostic staged = makeError(
                  "E9003", "panic unwind is not implemented in stage0",
                  "manifest", "config", entry.span);
              staged.isStaged = true;
              staged.feature = "panic-unwind";
              diagnostics.push_back(std::move(staged));
            } else {
              diagnostics.push_back(makeError(
                  "E1002", "unknown panic strategy '" + value + "'",
                  "manifest", "config", entry.span));
            }
          }
        } else if (entry.key == "stack") {
          std::string value;
          if (readStringEntry(entry, diagnostics, &value)) {
            manifest.panic.stackSpecified = true;
            if (value == "none") {
              manifest.panic.stack = PanicStack::None;
            } else if (value == "addresses") {
              manifest.panic.stack = PanicStack::Addresses;
            } else if (value == "symbols") {
              manifest.panic.stack = PanicStack::Symbols;
            } else {
              diagnostics.push_back(makeError(
                  "E1002", "unknown panic stack '" + value + "'", "manifest",
                  "config", entry.span));
            }
          }
        } else if (entry.key == "handler") {
          std::string value;
          if (readStringEntry(entry, diagnostics, &value)) {
            manifest.panic.handler = std::move(value);
            manifest.panic.hasHandler = !manifest.panic.handler.empty();
          }
        }
      }
      continue;
    }
    if (table.name == "oom") {
      oomTable = &table;
      rejectUnknownFields(table, {"strategy", "handler"}, diagnostics);
      for (const auto &entry : table.entries) {
        if (entry.key == "strategy") {
          std::string value;
          if (readStringEntry(entry, diagnostics, &value)) {
            manifest.oom.strategySpecified = true;
            if (value == "abort") {
              manifest.oom.strategy = OomStrategy::Abort;
            } else if (value == "trap") {
              manifest.oom.strategy = OomStrategy::Trap;
            } else if (value == "handler") {
              manifest.oom.strategy = OomStrategy::Handler;
            } else if (value == "panic") {
              manifest.oom.strategy = OomStrategy::Panic;
            } else {
              diagnostics.push_back(makeError(
                  "E1002", "unknown oom strategy '" + value + "'", "manifest",
                  "config", entry.span));
            }
          }
        } else if (entry.key == "handler") {
          std::string value;
          if (readStringEntry(entry, diagnostics, &value)) {
            manifest.oom.handler = std::move(value);
            manifest.oom.hasHandler = !manifest.oom.handler.empty();
          }
        }
      }
      continue;
    }
    if (table.name == "trust") {
      trustTable = &table;
      rejectUnknownFields(
          table,
          {"ffi", "rawMemory", "hardware", "inlineAsm", "interrupts",
           "threadSafety", "dependencyTrust", "requireReport",
           "allowedPackages"},
          diagnostics);
      for (const auto &entry : table.entries) {
        if (entry.key == "ffi") {
          readBoolEntry(entry, diagnostics, &manifest.trust.ffi);
        } else if (entry.key == "rawMemory") {
          readBoolEntry(entry, diagnostics, &manifest.trust.rawMemory);
        } else if (entry.key == "hardware") {
          readBoolEntry(entry, diagnostics, &manifest.trust.hardware);
        } else if (entry.key == "inlineAsm") {
          readBoolEntry(entry, diagnostics, &manifest.trust.inlineAsm);
        } else if (entry.key == "interrupts") {
          readBoolEntry(entry, diagnostics, &manifest.trust.interrupts);
        } else if (entry.key == "threadSafety") {
          readBoolEntry(entry, diagnostics, &manifest.trust.threadSafety);
        } else if (entry.key == "dependencyTrust") {
          readBoolEntry(entry, diagnostics, &manifest.trust.dependencyTrust);
        } else if (entry.key == "requireReport") {
          if (readBoolEntry(entry, diagnostics, &manifest.trust.requireReport))
            manifest.trust.requireReportSpecified = true;
        } else if (entry.key == "allowedPackages") {
          if (entry.value.kind != toml::Value::Kind::Array) {
            diagnostics.push_back(makeError(
                "E1001",
                "field 'allowedPackages' must be an array of strings",
                "manifest", "manifest", entry.span));
            continue;
          }
          manifest.trust.allowedPackagesSpecified = true;
          for (const auto &item : entry.value.array) {
            if (item.kind != toml::Value::Kind::String) {
              diagnostics.push_back(makeError(
                  "E1001", "trust.allowedPackages entries must be strings",
                  "manifest", "manifest", item.span));
              continue;
            }
            if (!isLegalLowerCamelIdentifier(item.stringValue)) {
              diagnostics.push_back(makeError(
                  "E1002",
                  "trust.allowedPackages entries must be legal Zeno "
                  "identifiers",
                  "manifest", "config", item.span));
              continue;
            }
            manifest.trust.allowedPackages.push_back(item.stringValue);
          }
        }
      }
      continue;
    }
    if (table.name == "dependencies") {
      for (const auto &entry : table.entries) {
        if (!isLegalLowerCamelIdentifier(entry.key)) {
          diagnostics.push_back(makeError(
              "E1001", "dependency key must be a legal Zeno identifier",
              "manifest", "dependency", entry.span));
          continue;
        }
        DependencySpec spec;
        spec.key = entry.key;
        spec.span = entry.span;
        if (entry.value.kind == toml::Value::Kind::String) {
          if (entry.value.stringValue == "builtin") {
            spec.source = DependencySource::Builtin;
            manifest.dependencies.push_back(std::move(spec));
          } else {
            diagnostics.push_back(makeError(
                "E1002", "dependency string form must be \"builtin\"",
                "manifest", "dependency", entry.span));
          }
          continue;
        }
        if (entry.value.kind != toml::Value::Kind::InlineTable) {
          diagnostics.push_back(makeError(
              "E1001",
              "dependency '" + entry.key +
                  "' must be \"builtin\" or an inline table",
              "manifest", "dependency", entry.span));
          continue;
        }

        bool hasPath = false;
        bool hasGit = false;
        bool hasRev = false;
        bool hasBranch = false;
        bool hasTag = false;
        bool hasVersion = false;
        bool hasRegistry = false;
        std::string path;
        std::string git;
        std::string rev;
        std::string branch;
        std::string tag;
        std::string version;
        std::string registry;
        TextSpan pathSpan = entry.span;
        TextSpan gitSpan = entry.span;
        TextSpan revSpan = entry.span;
        TextSpan branchSpan = entry.span;
        TextSpan tagSpan = entry.span;
        TextSpan versionSpan = entry.span;
        TextSpan registrySpan = entry.span;
        std::set<std::string_view> allowed = {
            "path", "git", "rev", "branch", "tag", "version", "registry"};
        for (const auto &field : entry.value.inlineTable) {
          if (!allowed.contains(field.key)) {
            diagnostics.push_back(makeError(
                "E1001", "unknown dependency field '" + field.key + "'",
                "manifest", "dependency", field.span));
            continue;
          }
          if (field.value == nullptr ||
              field.value->kind != toml::Value::Kind::String) {
            diagnostics.push_back(makeError(
                "E1001",
                "dependency field '" + field.key + "' must be a string",
                "manifest", "dependency", field.span));
            continue;
          }
          const std::string &value = field.value->stringValue;
          if (field.key == "path") {
            hasPath = true;
            path = value;
            pathSpan = field.span;
          } else if (field.key == "git") {
            hasGit = true;
            git = value;
            gitSpan = field.span;
          } else if (field.key == "rev") {
            hasRev = true;
            rev = value;
            revSpan = field.span;
          } else if (field.key == "branch") {
            hasBranch = true;
            branch = value;
            branchSpan = field.span;
          } else if (field.key == "tag") {
            hasTag = true;
            tag = value;
            tagSpan = field.span;
          } else if (field.key == "version") {
            hasVersion = true;
            version = value;
            versionSpan = field.span;
          } else if (field.key == "registry") {
            hasRegistry = true;
            registry = value;
            registrySpan = field.span;
          }
        }
        (void)branchSpan;
        (void)tagSpan;
        (void)registrySpan;
        (void)gitSpan;
        (void)revSpan;
        (void)pathSpan;

        if (hasPath && hasGit) {
          diagnostics.push_back(makeError(
              "E1002", "dependency cannot declare both path and git sources",
              "manifest", "dependency", entry.span));
          continue;
        }
        if (hasPath) {
          spec.source = DependencySource::Path;
          spec.path = path;
          if (path.empty()) {
            diagnostics.push_back(makeError(
                "E1004", "dependency path must not be empty", "manifest",
                "dependency", entry.span));
          } else if (isAbsoluteDependencyPath(path)) {
            diagnostics.push_back(makeError(
                "E1004", "dependency path must be relative, not absolute",
                "manifest", "dependency", entry.span));
          }
          if (hasVersion || hasGit || hasRegistry) {
            diagnostics.push_back(makeError(
                "E1002",
                "path dependency cannot declare git, version or registry "
                "fields",
                "manifest", "dependency", entry.span));
          }
          manifest.dependencies.push_back(std::move(spec));
          continue;
        }
        if (hasGit) {
          spec.source = DependencySource::Git;
          spec.gitUrl = git;
          spec.rev = rev;
          if (git.empty()) {
            diagnostics.push_back(makeError(
                "E1002", "git dependency must specify a repository URL",
                "manifest", "dependency", entry.span));
          }
          if (!hasRev || rev.empty()) {
            if (hasBranch) {
              diagnostics.push_back(makeError(
                  "E1002",
                  "git dependency must specify commit rev, not a floating "
                  "branch",
                  "manifest", "dependency", entry.span));
            } else if (hasTag) {
              diagnostics.push_back(makeError(
                  "E1002",
                  "git dependency must specify commit rev, not a floating tag",
                  "manifest", "dependency", entry.span));
            } else {
              diagnostics.push_back(makeError(
                  "E1002", "git dependency must specify commit rev",
                  "manifest", "dependency", entry.span));
            }
          } else if (!isFixedGitRev(rev)) {
            diagnostics.push_back(makeError(
                "E1002",
                "git dependency rev must be a fixed commit hash", "manifest",
                "dependency", entry.span));
          }
          if (hasVersion && !isExactDependencyVersion(version)) {
            diagnostics.push_back(makeError(
                "E1002", "dependency version must be exact", "manifest",
                "dependency", entry.span));
          }
          spec.version = version;
          manifest.dependencies.push_back(std::move(spec));
          continue;
        }
        if (hasVersion || hasRegistry) {
          spec.source = DependencySource::Registry;
          spec.version = version;
          spec.registry = registry;
          if (!hasVersion || version.empty()) {
            diagnostics.push_back(makeError(
                "E1002",
                "registry dependency must specify an exact version",
                "manifest", "dependency", entry.span));
          } else if (!isExactDependencyVersion(version)) {
            diagnostics.push_back(makeError(
                "E1002", "registry dependency version must be exact",
                "manifest", "dependency", entry.span));
          }
          manifest.dependencies.push_back(std::move(spec));
          continue;
        }
        diagnostics.push_back(makeError(
            "E1002", "dependency must specify path, git, or version",
            "manifest", "dependency", entry.span));
      }
      continue;
    }
    if (table.name == "workspace") {
      manifest.hasWorkspaceSection = true;
      rejectUnknownFields(table, {"members"}, diagnostics);
      bool hasMembers = false;
      for (const auto &entry : table.entries) {
        if (entry.key != "members")
          continue;
        hasMembers = true;
        if (entry.value.kind != toml::Value::Kind::Array) {
          diagnostics.push_back(makeError(
              "E1001", "field 'members' must be an array of strings",
              "manifest", "manifest", entry.span));
          continue;
        }
        for (const auto &item : entry.value.array) {
          if (item.kind != toml::Value::Kind::String) {
            diagnostics.push_back(makeError(
                "E1001", "workspace.members entries must be strings",
                "manifest", "manifest", item.span));
            continue;
          }
          const std::string &member = item.stringValue;
          if (member.empty() ||
              isAbsoluteDependencyPath(member)) {
            diagnostics.push_back(makeError(
                "E1002", "workspace member path must be relative", "manifest",
                "config", item.span));
            continue;
          }
          manifest.workspaceMembers.push_back({member, item.span});
        }
      }
      if (!hasMembers) {
        diagnostics.push_back(makeError(
            "E1002", "workspace.members is required", "manifest", "config",
            sectionAnchor(&table, manifestStart)));
      }
      continue;
    }
    diagnostics.push_back(makeError(
        "E1001", "unknown manifest section '" + table.name + "'", "manifest",
        "manifest", table.headerSpan));
  }

  if (!manifest.hasPackageSection && !manifest.hasWorkspaceSection) {
    diagnostics.push_back(makeError("E1003", "package.name is required",
                                    "manifest", "package", manifestStart));
  }

  const bool profileValid = manifest.target.profileValid;
  const auto profile = manifest.target.profile;

  // Defaults depend on the selected target profile.
  if (!manifest.allocator.defaultSpecified)
    manifest.allocator.defaultEnabled = profile == TargetProfile::Hosted;
  if (manifest.allocator.defaultEnabled && profileValid) {
    const bool hasProvider =
        manifest.allocator.hasSymbol || profile == TargetProfile::Hosted;
    if (!hasProvider) {
      diagnostics.push_back(makeError(
          "E1002",
          "default allocator requires allocator.symbol or a profile built-in "
          "provider",
          "manifest", "config",
          entrySpanOr(allocatorTable, "default",
                      sectionAnchor(allocatorTable, manifestStart))));
    }
  }

  if (!manifest.panic.strategySpecified) {
    manifest.panic.strategy = profile == TargetProfile::Hosted
                                  ? PanicStrategy::Abort
                                  : PanicStrategy::Trap;
  }
  if (!manifest.panic.stackSpecified) {
    manifest.panic.stack = profile == TargetProfile::Hosted
                               ? PanicStack::Symbols
                               : PanicStack::None;
  }
  if (manifest.panic.strategy == PanicStrategy::Handler &&
      !manifest.panic.hasHandler) {
    diagnostics.push_back(makeError(
        "E1002", "panic.handler is required when strategy is handler",
        "manifest", "config",
        entrySpanOr(panicTable, "strategy",
                    sectionAnchor(panicTable, manifestStart))));
  }
  if (profileValid && (profile == TargetProfile::Kernel ||
                       profile == TargetProfile::Embedded) &&
      manifest.panic.strategy != PanicStrategy::Handler &&
      manifest.panic.strategy != PanicStrategy::Unwind) {
    diagnostics.push_back(makeError(
        "E1002",
        std::string(profileName(profile)) +
            " profile requires handler panic strategy",
        "manifest", "config",
        entrySpanOr(panicTable, "strategy",
                    sectionAnchor(panicTable, manifestStart))));
  }

  if (!manifest.oom.strategySpecified) {
    manifest.oom.strategy = profile == TargetProfile::Hosted
                                ? OomStrategy::Abort
                                : OomStrategy::Trap;
  }
  if (manifest.oom.strategy == OomStrategy::Handler &&
      !manifest.oom.hasHandler) {
    diagnostics.push_back(makeError(
        "E1002", "oom.handler is required when strategy is handler",
        "manifest", "config",
        entrySpanOr(oomTable, "strategy",
                    sectionAnchor(oomTable, manifestStart))));
  }
  if (profileValid && (profile == TargetProfile::Kernel ||
                       profile == TargetProfile::Embedded) &&
      manifest.oom.strategy != OomStrategy::Handler) {
    diagnostics.push_back(makeError(
        "E1002",
        std::string(profileName(profile)) +
            " profile requires handler oom strategy",
        "manifest", "config",
        entrySpanOr(oomTable, "strategy",
                    sectionAnchor(oomTable, manifestStart))));
  }

  if (profileValid && profile == TargetProfile::Hosted) {
    const std::array<std::pair<std::string_view, bool>, 3> capabilities = {{
        {"hardware", manifest.trust.hardware},
        {"inlineAsm", manifest.trust.inlineAsm},
        {"interrupts", manifest.trust.interrupts},
    }};
    for (const auto &[name, enabled] : capabilities) {
      if (!enabled)
        continue;
      diagnostics.push_back(makeError(
          "E1002",
          "hosted profile cannot enable " + std::string(name) +
              " trust capability",
          "manifest", "config",
          entrySpanOr(trustTable, name,
                      sectionAnchor(trustTable, manifestStart))));
    }
  }
  if (profileValid && (profile == TargetProfile::Kernel ||
                       profile == TargetProfile::Embedded) &&
      !manifest.trust.requireReport) {
    TextSpan anchor = sectionAnchor(trustTable, manifestStart);
    if (trustTable == nullptr) {
      anchor = sectionAnchor(targetTable, manifestStart);
    }
    diagnostics.push_back(makeError(
        "E1002",
        std::string(profileName(profile)) +
            " profile requires trust.requireReport = true",
        "manifest", "config", anchor));
  }

  if (manifest.package.hasName) {
    for (const auto &dependency : manifest.dependencies) {
      if (dependency.key == manifest.package.name) {
        diagnostics.push_back(makeError(
            "E1003",
            "dependency key conflicts with package name '" +
                dependency.key + "'",
            "manifest", "package", dependency.span));
      }
      if ((dependency.key == "core" || dependency.key == "alloc" ||
           dependency.key == "std") &&
          dependency.source != DependencySource::Builtin) {
        diagnostics.push_back(makeError(
            "E1002",
            "dependency key conflicts with built-in package '" +
                dependency.key + "'",
            "manifest", "dependency", dependency.span));
      }
    }
  }

  if (!manifest.package.name.empty()) {
    for (auto &diagnostic : diagnostics) {
      if (diagnostic.package.empty())
        diagnostic.package = manifest.package.name;
    }
  }

  result.diagnostics = std::move(diagnostics);
  if (!hasErrorDiagnostic(result.diagnostics))
    result.manifest = std::move(manifest);
  return result;
}

ManifestParseResult parseManifestFile(const std::filesystem::path &path,
                                      std::string displayFile) {
  if (displayFile.empty())
    displayFile = path.generic_string();
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    ManifestParseResult result;
    result.diagnostics.push_back(makeError(
        "E1001", "cannot read manifest file '" + path.string() + "'",
        "manifest", "io", zeroSpan(displayFile)));
    return result;
  }
  const std::string text((std::istreambuf_iterator<char>(input)),
                         std::istreambuf_iterator<char>());
  return parseManifestText(text, std::move(displayFile));
}

} // namespace zeno::stage0
