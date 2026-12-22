#include "api_summary.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string_view>
#include <system_error>
#include <tuple>
#include <unistd.h>
#include <utility>

namespace zeno::stage0 {
namespace {

TextSpan zeroSpan(std::string file) {
  return {std::move(file), {0, 1, 1}, {0, 1, 1}};
}

TextSpan spanAtLine(const std::string &file, const std::string &text,
                    std::uint32_t lineNumber) {
  if (lineNumber == 0)
    lineNumber = 1;
  std::uint32_t currentLine = 1;
  std::size_t start = 0;
  while (currentLine < lineNumber && start < text.size()) {
    const std::size_t newline = text.find('\n', start);
    if (newline == std::string::npos) {
      start = text.size();
      break;
    }
    start = newline + 1;
    ++currentLine;
  }
  if (start > text.size())
    start = text.size();
  std::size_t end = text.find('\n', start);
  if (end == std::string::npos)
    end = text.size();
  std::size_t contentEnd = end;
  if (contentEnd > start && text[contentEnd - 1] == '\r')
    --contentEnd;
  return {file,
          {static_cast<std::uint32_t>(start), lineNumber, 1},
          {static_cast<std::uint32_t>(contentEnd), lineNumber,
           static_cast<std::uint32_t>(contentEnd - start + 1)}};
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

std::string quoteString(std::string_view text) {
  std::string out;
  out.reserve(text.size() + 2);
  out.push_back('"');
  for (const unsigned char byte : text) {
    switch (byte) {
    case '\\':
      out += "\\\\";
      break;
    case '"':
      out += "\\\"";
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
      if (byte < 0x20U || byte == 0x7fU) {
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
  out.push_back('"');
  return out;
}

std::string formatStringList(const std::vector<std::string> &values) {
  std::string out = "[";
  for (std::size_t index = 0; index < values.size(); ++index) {
    if (index != 0)
      out += ", ";
    out += quoteString(values[index]);
  }
  out.push_back(']');
  return out;
}

void skipSpaces(std::string_view text, std::size_t &position) {
  while (position < text.size() &&
         (text[position] == ' ' || text[position] == '\t'))
    ++position;
}

std::string_view trim(std::string_view text) {
  std::size_t begin = 0;
  while (begin < text.size() &&
         (text[begin] == ' ' || text[begin] == '\t' || text[begin] == '\r'))
    ++begin;
  std::size_t end = text.size();
  while (end > begin &&
         (text[end - 1] == ' ' || text[end - 1] == '\t' ||
          text[end - 1] == '\r'))
    --end;
  return text.substr(begin, end - begin);
}

int hexValue(char value) {
  if (value >= '0' && value <= '9')
    return value - '0';
  if (value >= 'a' && value <= 'f')
    return value - 'a' + 10;
  if (value >= 'A' && value <= 'F')
    return value - 'A' + 10;
  return -1;
}

bool parseQuoted(std::string_view text, std::size_t &position,
                 std::string &out) {
  if (position >= text.size() || text[position] != '"')
    return false;
  ++position;
  out.clear();
  while (position < text.size()) {
    const char current = text[position++];
    if (current == '"')
      return true;
    if (current != '\\') {
      out.push_back(current);
      continue;
    }
    if (position >= text.size())
      return false;
    const char escaped = text[position++];
    switch (escaped) {
    case '\\':
      out.push_back('\\');
      break;
    case '"':
      out.push_back('"');
      break;
    case 'b':
      out.push_back('\b');
      break;
    case 'f':
      out.push_back('\f');
      break;
    case 'n':
      out.push_back('\n');
      break;
    case 'r':
      out.push_back('\r');
      break;
    case 't':
      out.push_back('\t');
      break;
    case 'u': {
      if (position + 4 > text.size())
        return false;
      std::uint32_t codePoint = 0;
      for (int index = 0; index < 4; ++index) {
        const int digit = hexValue(text[position + index]);
        if (digit < 0)
          return false;
        codePoint = (codePoint << 4U) | static_cast<std::uint32_t>(digit);
      }
      position += 4;
      appendUtf8(out, codePoint);
      break;
    }
    default:
      return false;
    }
  }
  return false;
}

bool parseStringList(std::string_view text, std::size_t &position,
                     std::vector<std::string> &out) {
  out.clear();
  if (position >= text.size() || text[position] != '[')
    return false;
  ++position;
  skipSpaces(text, position);
  if (position < text.size() && text[position] == ']') {
    ++position;
    return true;
  }
  while (position < text.size()) {
    std::string value;
    if (!parseQuoted(text, position, value))
      return false;
    out.push_back(std::move(value));
    skipSpaces(text, position);
    if (position < text.size() && text[position] == ',') {
      ++position;
      skipSpaces(text, position);
      continue;
    }
    if (position < text.size() && text[position] == ']') {
      ++position;
      return true;
    }
    return false;
  }
  return false;
}

struct ParsedApi {
  std::string packageName;
  std::uint32_t packageLine = 1;
  std::vector<PublicApiItem> items;
  std::map<std::string, std::uint32_t> itemLines;
};

struct ApiParseOutcome {
  bool ok = false;
  ParsedApi api;
  std::uint32_t errorLine = 1;
  std::string error;
};

ApiParseOutcome parseApiText(const std::string &text) {
  std::vector<std::string> lines;
  std::size_t cursor = 0;
  while (true) {
    const std::size_t newline = text.find('\n', cursor);
    const std::size_t end =
        newline == std::string::npos ? text.size() : newline;
    std::string line = text.substr(cursor, end - cursor);
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    lines.push_back(std::move(line));
    if (newline == std::string::npos)
      break;
    cursor = newline + 1;
  }

  auto fail = [](std::uint32_t line, std::string message) {
    ApiParseOutcome outcome;
    outcome.ok = false;
    outcome.errorLine = line;
    outcome.error = std::move(message);
    return outcome;
  };

  std::size_t index = 0;
  std::uint32_t lineNumber = 1;
  auto skipIgnored = [&]() {
    while (index < lines.size()) {
      const std::string_view content = trim(lines[index]);
      if (!content.empty() && content.front() != '#')
        return;
      ++index;
      ++lineNumber;
    }
  };

  skipIgnored();
  if (index >= lines.size())
    return fail(1, "missing 'zeno-api 1' header");
  if (trim(lines[index]) != "zeno-api 1")
    return fail(lineNumber, "expected 'zeno-api 1' header");
  ++index;
  ++lineNumber;

  ParsedApi api;
  bool havePackage = false;
  while (index < lines.size()) {
    const std::string_view content = trim(lines[index]);
    if (content.empty() || content.front() == '#') {
      ++index;
      ++lineNumber;
      continue;
    }
    if (!havePackage) {
      if (!content.starts_with("package "))
        return fail(lineNumber, "expected package declaration");
      std::string_view rest = content.substr(8);
      std::size_t position = 0;
      skipSpaces(rest, position);
      std::string name;
      if (!parseQuoted(rest, position, name))
        return fail(lineNumber, "invalid package name");
      skipSpaces(rest, position);
      if (position != rest.size())
        return fail(lineNumber, "unexpected characters after package name");
      api.packageName = std::move(name);
      api.packageLine = lineNumber;
      havePackage = true;
      ++index;
      ++lineNumber;
      continue;
    }

    if (!content.starts_with("item "))
      return fail(lineNumber, "expected item block");
    std::string_view rest = content.substr(5);
    std::size_t position = 0;
    skipSpaces(rest, position);
    std::string symbol;
    if (!parseQuoted(rest, position, symbol))
      return fail(lineNumber, "invalid item symbol");
    skipSpaces(rest, position);
    if (position >= rest.size() || rest[position] != '{')
      return fail(lineNumber, "expected '{' after item symbol");
    ++position;
    skipSpaces(rest, position);
    if (position != rest.size())
      return fail(lineNumber, "unexpected characters after '{'");
    if (api.itemLines.contains(symbol))
      return fail(lineNumber, "duplicate item '" + symbol + "'");

    PublicApiItem item;
    item.symbol = std::move(symbol);
    const std::uint32_t itemLine = lineNumber;
    bool sawKind = false;
    bool sawSignature = false;
    bool sawView = false;
    bool sawEffects = false;
    bool sawContracts = false;
    bool closed = false;
    ++index;
    ++lineNumber;
    while (index < lines.size()) {
      const std::string_view fieldLine = trim(lines[index]);
      if (fieldLine.empty() || fieldLine.front() == '#') {
        ++index;
        ++lineNumber;
        continue;
      }
      if (fieldLine == "}") {
        closed = true;
        ++index;
        ++lineNumber;
        break;
      }
      std::size_t split = 0;
      while (split < fieldLine.size() && fieldLine[split] != ' ' &&
             fieldLine[split] != '\t')
        ++split;
      const std::string_view key = fieldLine.substr(0, split);
      std::size_t valuePosition = split;
      skipSpaces(fieldLine, valuePosition);
      bool parsed = false;
      if (key == "kind") {
        if (sawKind)
          return fail(lineNumber, "duplicate item field 'kind'");
        parsed = parseQuoted(fieldLine, valuePosition, item.kind);
        sawKind = true;
      } else if (key == "signature") {
        if (sawSignature)
          return fail(lineNumber, "duplicate item field 'signature'");
        parsed = parseQuoted(fieldLine, valuePosition, item.signature);
        sawSignature = true;
      } else if (key == "view") {
        if (sawView)
          return fail(lineNumber, "duplicate item field 'view'");
        parsed = parseQuoted(fieldLine, valuePosition, item.viewKind);
        sawView = true;
      } else if (key == "effects") {
        if (sawEffects)
          return fail(lineNumber, "duplicate item field 'effects'");
        parsed = parseStringList(fieldLine, valuePosition, item.effects);
        sawEffects = true;
      } else if (key == "contracts") {
        if (sawContracts)
          return fail(lineNumber, "duplicate item field 'contracts'");
        parsed = parseStringList(fieldLine, valuePosition, item.contracts);
        sawContracts = true;
      } else {
        return fail(lineNumber,
                    "unknown item field '" + std::string(key) + "'");
      }
      if (!parsed)
        return fail(lineNumber,
                    "invalid value for field '" + std::string(key) + "'");
      skipSpaces(fieldLine, valuePosition);
      if (valuePosition != fieldLine.size())
        return fail(lineNumber,
                    "unexpected characters after field '" +
                        std::string(key) + "'");
      ++index;
      ++lineNumber;
    }
    if (!closed)
      return fail(itemLine, "unterminated item block");
    if (!(sawKind && sawSignature && sawView && sawEffects && sawContracts))
      return fail(itemLine,
                  "item '" + item.symbol + "' is missing required fields");
    api.itemLines.emplace(item.symbol, itemLine);
    api.items.push_back(std::move(item));
  }
  if (!havePackage)
    return fail(1, "missing package declaration");

  ApiParseOutcome outcome;
  outcome.ok = true;
  outcome.api = std::move(api);
  return outcome;
}

const PublicApiItem *findSymbol(const std::vector<PublicApiItem> &items,
                                std::string_view symbol) {
  for (const auto &item : items) {
    if (item.symbol == symbol)
      return &item;
  }
  return nullptr;
}

struct StructuralDiff {
  enum class Kind : std::uint8_t { Added, Removed, Changed };
  Kind kind = Kind::Changed;
  std::string symbol;
  std::vector<std::string> fields;
  const PublicApiItem *previous = nullptr;
  const PublicApiItem *current = nullptr;
  std::uint32_t oldLine = 0;
};

std::vector<std::string> changedFields(const PublicApiItem &previous,
                                       const PublicApiItem &current) {
  std::vector<std::string> fields;
  if (previous.kind != current.kind)
    fields.emplace_back("kind");
  if (previous.signature != current.signature)
    fields.emplace_back("signature");
  if (previous.effects != current.effects)
    fields.emplace_back("effects");
  if (previous.contracts != current.contracts)
    fields.emplace_back("contracts");
  if (previous.viewKind != current.viewKind)
    fields.emplace_back("viewKind");
  return fields;
}

std::vector<StructuralDiff>
collectStructuralDiffs(const ParsedApi &previous,
                       const PublicApiSummary &actual) {
  std::set<std::string> symbols;
  for (const auto &item : previous.items)
    symbols.insert(item.symbol);
  for (const auto &item : actual.items)
    symbols.insert(item.symbol);

  std::vector<StructuralDiff> diffs;
  for (const auto &symbol : symbols) {
    const PublicApiItem *oldItem = findSymbol(previous.items, symbol);
    const PublicApiItem *newItem = findSymbol(actual.items, symbol);
    if (oldItem == nullptr && newItem != nullptr) {
      StructuralDiff diff;
      diff.kind = StructuralDiff::Kind::Added;
      diff.symbol = symbol;
      diff.current = newItem;
      diffs.push_back(std::move(diff));
    } else if (oldItem != nullptr && newItem == nullptr) {
      StructuralDiff diff;
      diff.kind = StructuralDiff::Kind::Removed;
      diff.symbol = symbol;
      diff.previous = oldItem;
      const auto line = previous.itemLines.find(symbol);
      if (line != previous.itemLines.end())
        diff.oldLine = line->second;
      diffs.push_back(std::move(diff));
    } else if (oldItem != nullptr && newItem != nullptr) {
      StructuralDiff diff;
      diff.kind = StructuralDiff::Kind::Changed;
      diff.symbol = symbol;
      diff.previous = oldItem;
      diff.current = newItem;
      diff.fields = changedFields(*oldItem, *newItem);
      const auto line = previous.itemLines.find(symbol);
      if (line != previous.itemLines.end())
        diff.oldLine = line->second;
      if (!diff.fields.empty())
        diffs.push_back(std::move(diff));
    }
  }
  return diffs;
}

std::string joinFields(const std::vector<std::string> &fields) {
  std::string out;
  for (std::size_t index = 0; index < fields.size(); ++index) {
    if (index != 0)
      out += ", ";
    out += fields[index];
  }
  return out;
}

std::string fieldValue(const PublicApiItem &item, std::string_view field) {
  if (field == "kind")
    return quoteString(item.kind);
  if (field == "signature")
    return quoteString(item.signature);
  if (field == "effects")
    return formatStringList(item.effects);
  if (field == "contracts")
    return formatStringList(item.contracts);
  if (field == "viewKind")
    return quoteString(item.viewKind);
  return {};
}

TextSpan itemSpan(const PublicApiItem &item, const std::string &fallbackFile,
                  const std::string &text) {
  if (!item.span.file.empty() && item.span.begin.line != 0)
    return item.span;
  return spanAtLine(fallbackFile, text, 1);
}

Diagnostic apiError(std::string message, TextSpan span,
                    const std::string &package) {
  return makeError("E0312", std::move(message), "api", "api", std::move(span),
                   package);
}

bool readFileText(const std::filesystem::path &path, std::string &contents) {
  std::ifstream input(path, std::ios::binary);
  if (!input)
    return false;
  contents.assign(std::istreambuf_iterator<char>(input),
                  std::istreambuf_iterator<char>());
  return static_cast<bool>(input) || input.eof();
}

} // namespace

std::string formatPublicApi(const PublicApiSummary &summary) {
  std::vector<PublicApiItem> items = summary.items;
  std::stable_sort(items.begin(), items.end(),
                   [](const PublicApiItem &left, const PublicApiItem &right) {
                     return std::tie(left.symbol, left.kind, left.signature,
                                     left.effects, left.contracts,
                                     left.viewKind) <
                            std::tie(right.symbol, right.kind, right.signature,
                                     right.effects, right.contracts,
                                     right.viewKind);
                   });
  std::string out;
  out += "zeno-api 1\n";
  out += "package " + quoteString(summary.packageName) + "\n";
  for (const auto &item : items) {
    out += '\n';
    out += "item " + quoteString(item.symbol) + " {\n";
    out += "  kind " + quoteString(item.kind) + "\n";
    out += "  signature " + quoteString(item.signature) + "\n";
    out += "  view " + quoteString(item.viewKind) + "\n";
    out += "  effects " + formatStringList(item.effects) + "\n";
    out += "  contracts " + formatStringList(item.contracts) + "\n";
    out += "}\n";
  }
  return out;
}

std::vector<Diagnostic>
comparePublicApiFile(const std::filesystem::path &apiFile,
                     const PublicApiSummary &actual) {
  const std::string displayFile = apiFile.generic_string();
  std::error_code error;
  const bool exists = std::filesystem::exists(apiFile, error);
  if (error || !exists) {
    return {apiError("public API summary '" + displayFile +
                         "' is missing; run 'zeno api --update'",
                     zeroSpan(displayFile), actual.packageName)};
  }
  if (!std::filesystem::is_regular_file(apiFile, error)) {
    return {makeError("E1001",
                      "public API summary '" + displayFile +
                          "' is not a regular file",
                      "api", "io", zeroSpan(displayFile), actual.packageName)};
  }
  std::string previousText;
  if (!readFileText(apiFile, previousText)) {
    return {makeError("E1001",
                      "cannot read public API summary '" + displayFile + "'",
                      "api", "io", zeroSpan(displayFile), actual.packageName)};
  }
  if (previousText == formatPublicApi(actual))
    return {};

  ApiParseOutcome parsed = parseApiText(previousText);
  if (!parsed.ok) {
    return {apiError(
        "public API summary '" + displayFile +
            "' is malformed or out of date at line " +
            std::to_string(parsed.errorLine) + " (" + parsed.error +
            "); run 'zeno api --update'",
        spanAtLine(displayFile, previousText, parsed.errorLine),
        actual.packageName)};
  }

  std::vector<Diagnostic> diagnostics;
  if (parsed.api.packageName != actual.packageName) {
    Diagnostic diagnostic = apiError(
        "public API package changed from '" + parsed.api.packageName +
            "' to '" + actual.packageName + "'; run 'zeno api --update'",
        spanAtLine(displayFile, previousText, parsed.api.packageLine),
        actual.packageName);
    diagnostic.notes.push_back("previous package: " +
                               parsed.api.packageName);
    diagnostic.notes.push_back("updated package: " + actual.packageName);
    diagnostics.push_back(std::move(diagnostic));
  }

  for (const auto &diff :
       collectStructuralDiffs(parsed.api, actual)) {
    if (diff.kind == StructuralDiff::Kind::Added) {
      Diagnostic diagnostic = apiError(
          "public API item '" + diff.symbol +
              "' was added; run 'zeno api --update'",
          itemSpan(*diff.current, displayFile, previousText),
          actual.packageName);
      diagnostic.notes.push_back("new item: kind=" +
                                 quoteString(diff.current->kind) +
                                 ", signature=" +
                                 quoteString(diff.current->signature));
      diagnostics.push_back(std::move(diagnostic));
    } else if (diff.kind == StructuralDiff::Kind::Removed) {
      Diagnostic diagnostic = apiError(
          "public API item '" + diff.symbol +
              "' was removed; run 'zeno api --update'",
          spanAtLine(displayFile, previousText, diff.oldLine > 0
                                                       ? diff.oldLine
                                                       : 1),
          actual.packageName);
      diagnostic.notes.push_back("removed item: kind=" +
                                 quoteString(diff.previous->kind) +
                                 ", signature=" +
                                 quoteString(diff.previous->signature));
      diagnostics.push_back(std::move(diagnostic));
    } else {
      Diagnostic diagnostic = apiError(
          "public API item '" + diff.symbol + "' changed (" +
              joinFields(diff.fields) + "); run 'zeno api --update'",
          itemSpan(*diff.current, displayFile, previousText),
          actual.packageName);
      for (const auto &field : diff.fields) {
        diagnostic.notes.push_back("old " + field + ": " +
                                   fieldValue(*diff.previous, field));
        diagnostic.notes.push_back("new " + field + ": " +
                                   fieldValue(*diff.current, field));
      }
      diagnostics.push_back(std::move(diagnostic));
    }
  }

  if (diagnostics.empty()) {
    diagnostics.push_back(apiError(
        "public API summary '" + displayFile +
            "' is not canonical; run 'zeno api --update'",
        spanAtLine(displayFile, previousText, 1), actual.packageName));
  }
  return diagnostics;
}

std::vector<Diagnostic>
writePublicApiFile(const std::filesystem::path &apiFile,
                   const PublicApiSummary &summary) {
  const std::string displayFile = apiFile.generic_string();
  const std::string content = formatPublicApi(summary);
  std::error_code error;
  if (apiFile.has_parent_path()) {
    std::filesystem::create_directories(apiFile.parent_path(), error);
    if (error) {
      return {makeError(
          "E1001",
          "cannot create directory for public API summary '" + displayFile +
              "'",
          "api", "io", zeroSpan(displayFile), summary.packageName)};
    }
  }
  static std::atomic<std::uint64_t> sequence{0};
  std::filesystem::path temporary = apiFile;
  temporary += ".tmp." + std::to_string(::getpid()) + "." +
               std::to_string(sequence.fetch_add(1));
  {
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    output << content;
    output.flush();
    if (!output) {
      output.close();
      std::filesystem::remove(temporary, error);
      return {makeError(
          "E1001",
          "cannot write public API summary '" + displayFile + "'", "api",
          "io", zeroSpan(displayFile), summary.packageName)};
    }
  }
  std::filesystem::rename(temporary, apiFile, error);
  if (error) {
    std::filesystem::remove(temporary, error);
    return {makeError(
        "E1001", "cannot replace public API summary '" + displayFile + "'",
        "api", "io", zeroSpan(displayFile), summary.packageName)};
  }
  return {};
}

std::vector<std::string>
describePublicApiChanges(const std::filesystem::path &apiFile,
                         const PublicApiSummary &summary) {
  const std::string displayFile = apiFile.generic_string();
  std::error_code error;
  const bool exists = std::filesystem::exists(apiFile, error);
  std::vector<std::string> changes;
  if (error || !exists) {
    std::vector<PublicApiItem> items = summary.items;
    std::stable_sort(items.begin(), items.end(),
                     [](const PublicApiItem &left, const PublicApiItem &right) {
                       return left.symbol < right.symbol;
                     });
    for (const auto &item : items)
      changes.push_back("+ " + item.symbol);
    if (changes.empty())
      changes.push_back("+ package " + summary.packageName);
    return changes;
  }
  std::string previousText;
  if (!readFileText(apiFile, previousText))
    return {"~ " + displayFile + " (unreadable)"};
  if (previousText == formatPublicApi(summary))
    return changes;

  ApiParseOutcome parsed = parseApiText(previousText);
  if (!parsed.ok) {
    changes.push_back("~ " + displayFile + " (malformed)");
    return changes;
  }
  if (parsed.api.packageName != summary.packageName)
    changes.push_back("~ package: " + parsed.api.packageName + " -> " +
                      summary.packageName);
  for (const auto &diff : collectStructuralDiffs(parsed.api, summary)) {
    if (diff.kind == StructuralDiff::Kind::Added) {
      changes.push_back("+ " + diff.symbol);
    } else if (diff.kind == StructuralDiff::Kind::Removed) {
      changes.push_back("- " + diff.symbol);
    } else {
      changes.push_back("~ " + diff.symbol + ": " +
                        joinFields(diff.fields));
    }
  }
  if (changes.empty())
    changes.push_back("~ " + displayFile + " (reformatted)");
  return changes;
}

} // namespace zeno::stage0
