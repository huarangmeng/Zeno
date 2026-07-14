#include "c_bindgen.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <map>
#include <optional>
#include <poll.h>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#include <variant>

#ifndef ZENO_LLVM_CLANG
#define ZENO_LLVM_CLANG "clang"
#endif

namespace zeno::stage0 {
namespace {

class Json {
public:
  using Object = std::map<std::string, Json>;
  using Array = std::vector<Json>;
  using Value = std::variant<std::nullptr_t, bool, std::string, Object, Array>;

  Json() : value_(nullptr) {}
  explicit Json(bool value) : value_(value) {}
  explicit Json(std::string value) : value_(std::move(value)) {}
  explicit Json(Object value) : value_(std::move(value)) {}
  explicit Json(Array value) : value_(std::move(value)) {}

  [[nodiscard]] const Object *object() const {
    return std::get_if<Object>(&value_);
  }
  [[nodiscard]] const Array *array() const {
    return std::get_if<Array>(&value_);
  }
  [[nodiscard]] const std::string *string() const {
    return std::get_if<std::string>(&value_);
  }
  [[nodiscard]] const bool *boolean() const {
    return std::get_if<bool>(&value_);
  }
  [[nodiscard]] const Json *get(std::string_view key) const {
    const auto *items = object();
    if (items == nullptr)
      return nullptr;
    const auto found = items->find(std::string(key));
    return found == items->end() ? nullptr : &found->second;
  }
  [[nodiscard]] std::string text(std::string_view key) const {
    const auto *item = get(key);
    const auto *value = item == nullptr ? nullptr : item->string();
    return value == nullptr ? std::string{} : *value;
  }
  [[nodiscard]] bool flag(std::string_view key) const {
    const auto *item = get(key);
    const auto *value = item == nullptr ? nullptr : item->boolean();
    return value != nullptr && *value;
  }

private:
  Value value_;
};

class JsonParser {
public:
  explicit JsonParser(std::string_view input) : input_(input) {}

  Json parse() {
    skipWhitespace();
    auto result = parseValue();
    skipWhitespace();
    if (position_ != input_.size())
      fail("trailing characters after JSON value");
    return result;
  }

private:
  [[noreturn]] void fail(std::string_view message) const {
    throw std::runtime_error(std::string(message) + " at byte " +
                             std::to_string(position_));
  }

  void skipWhitespace() {
    while (position_ < input_.size() &&
           std::isspace(static_cast<unsigned char>(input_[position_])) != 0)
      ++position_;
  }

  bool consume(char expected) {
    if (position_ < input_.size() && input_[position_] == expected) {
      ++position_;
      return true;
    }
    return false;
  }

  void require(char expected) {
    if (!consume(expected))
      fail(std::string("expected '") + expected + "'");
  }

  Json parseValue() {
    if (position_ >= input_.size())
      fail("unexpected end of JSON");
    switch (input_[position_]) {
    case '{':
      return parseObject();
    case '[':
      return parseArray();
    case '"':
      return Json(parseString());
    case 't':
      requireWord("true");
      return Json(true);
    case 'f':
      requireWord("false");
      return Json(false);
    case 'n':
      requireWord("null");
      return Json();
    default:
      if (input_[position_] == '-' ||
          std::isdigit(static_cast<unsigned char>(input_[position_])) != 0)
        return Json(parseNumber());
      fail("invalid JSON value");
    }
  }

  Json parseObject() {
    require('{');
    skipWhitespace();
    Json::Object result;
    if (consume('}'))
      return Json(std::move(result));
    while (true) {
      if (position_ >= input_.size() || input_[position_] != '"')
        fail("expected JSON object key");
      auto key = parseString();
      skipWhitespace();
      require(':');
      skipWhitespace();
      if (!result.emplace(std::move(key), parseValue()).second)
        fail("duplicate JSON object key");
      skipWhitespace();
      if (consume('}'))
        break;
      require(',');
      skipWhitespace();
    }
    return Json(std::move(result));
  }

  Json parseArray() {
    require('[');
    skipWhitespace();
    Json::Array result;
    if (consume(']'))
      return Json(std::move(result));
    while (true) {
      result.push_back(parseValue());
      skipWhitespace();
      if (consume(']'))
        break;
      require(',');
      skipWhitespace();
    }
    return Json(std::move(result));
  }

  static void appendUtf8(std::string &output, std::uint32_t value) {
    if (value <= 0x7f) {
      output.push_back(static_cast<char>(value));
    } else if (value <= 0x7ff) {
      output.push_back(static_cast<char>(0xc0 | (value >> 6)));
      output.push_back(static_cast<char>(0x80 | (value & 0x3f)));
    } else if (value <= 0xffff) {
      output.push_back(static_cast<char>(0xe0 | (value >> 12)));
      output.push_back(static_cast<char>(0x80 | ((value >> 6) & 0x3f)));
      output.push_back(static_cast<char>(0x80 | (value & 0x3f)));
    } else {
      output.push_back(static_cast<char>(0xf0 | (value >> 18)));
      output.push_back(static_cast<char>(0x80 | ((value >> 12) & 0x3f)));
      output.push_back(static_cast<char>(0x80 | ((value >> 6) & 0x3f)));
      output.push_back(static_cast<char>(0x80 | (value & 0x3f)));
    }
  }

  std::uint32_t parseHex4() {
    std::uint32_t value = 0;
    for (int i = 0; i < 4; ++i) {
      if (position_ >= input_.size())
        fail("truncated unicode escape");
      const char ch = input_[position_++];
      value <<= 4;
      if (ch >= '0' && ch <= '9')
        value += static_cast<std::uint32_t>(ch - '0');
      else if (ch >= 'a' && ch <= 'f')
        value += static_cast<std::uint32_t>(ch - 'a' + 10);
      else if (ch >= 'A' && ch <= 'F')
        value += static_cast<std::uint32_t>(ch - 'A' + 10);
      else
        fail("invalid unicode escape");
    }
    return value;
  }

  std::string parseString() {
    require('"');
    std::string result;
    while (position_ < input_.size()) {
      const char ch = input_[position_++];
      if (ch == '"')
        return result;
      if (static_cast<unsigned char>(ch) < 0x20)
        fail("control character in JSON string");
      if (ch != '\\') {
        result.push_back(ch);
        continue;
      }
      if (position_ >= input_.size())
        fail("truncated JSON escape");
      switch (input_[position_++]) {
      case '"':
        result.push_back('"');
        break;
      case '\\':
        result.push_back('\\');
        break;
      case '/':
        result.push_back('/');
        break;
      case 'b':
        result.push_back('\b');
        break;
      case 'f':
        result.push_back('\f');
        break;
      case 'n':
        result.push_back('\n');
        break;
      case 'r':
        result.push_back('\r');
        break;
      case 't':
        result.push_back('\t');
        break;
      case 'u': {
        auto value = parseHex4();
        if (value >= 0xd800 && value <= 0xdbff) {
          if (position_ + 2 > input_.size() || input_[position_] != '\\' ||
              input_[position_ + 1] != 'u')
            fail("missing low surrogate");
          position_ += 2;
          const auto low = parseHex4();
          if (low < 0xdc00 || low > 0xdfff)
            fail("invalid low surrogate");
          value = 0x10000 + ((value - 0xd800) << 10) + (low - 0xdc00);
        } else if (value >= 0xdc00 && value <= 0xdfff) {
          fail("unexpected low surrogate");
        }
        appendUtf8(result, value);
        break;
      }
      default:
        fail("invalid JSON escape");
      }
    }
    fail("unterminated JSON string");
  }

  std::string parseNumber() {
    const auto begin = position_;
    consume('-');
    if (consume('0')) {
    } else {
      if (position_ >= input_.size() ||
          !std::isdigit(static_cast<unsigned char>(input_[position_])))
        fail("invalid JSON number");
      while (position_ < input_.size() &&
             std::isdigit(static_cast<unsigned char>(input_[position_])))
        ++position_;
    }
    if (consume('.')) {
      if (position_ >= input_.size() ||
          !std::isdigit(static_cast<unsigned char>(input_[position_])))
        fail("invalid JSON fraction");
      while (position_ < input_.size() &&
             std::isdigit(static_cast<unsigned char>(input_[position_])))
        ++position_;
    }
    if (position_ < input_.size() &&
        (input_[position_] == 'e' || input_[position_] == 'E')) {
      ++position_;
      if (position_ < input_.size() &&
          (input_[position_] == '+' || input_[position_] == '-'))
        ++position_;
      if (position_ >= input_.size() ||
          !std::isdigit(static_cast<unsigned char>(input_[position_])))
        fail("invalid JSON exponent");
      while (position_ < input_.size() &&
             std::isdigit(static_cast<unsigned char>(input_[position_])))
        ++position_;
    }
    return std::string(input_.substr(begin, position_ - begin));
  }

  void requireWord(std::string_view word) {
    if (input_.substr(position_, word.size()) != word)
      fail("invalid JSON keyword");
    position_ += word.size();
  }

  std::string_view input_;
  std::size_t position_ = 0;
};

struct ProcessResult {
  int exitCode = -1;
  std::string output;
  std::string error;
  std::string launchError;
};

void drainFd(int &fd, std::string &destination) {
  char buffer[8192];
  while (fd >= 0) {
    const auto count = read(fd, buffer, sizeof(buffer));
    if (count > 0) {
      destination.append(buffer, static_cast<std::size_t>(count));
      continue;
    }
    if (count == 0) {
      close(fd);
      fd = -1;
      return;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK)
      return;
    if (errno == EINTR)
      continue;
    close(fd);
    fd = -1;
  }
}

ProcessResult runProcess(const std::vector<std::string> &arguments) {
  ProcessResult result;
  if (arguments.empty()) {
    result.launchError = "empty process argument list";
    return result;
  }
  int outputPipe[2];
  int errorPipe[2];
  if (pipe(outputPipe) != 0) {
    result.launchError = std::string("pipe failed: ") + std::strerror(errno);
    return result;
  }
  if (pipe(errorPipe) != 0) {
    result.launchError = std::string("pipe failed: ") + std::strerror(errno);
    close(outputPipe[0]);
    close(outputPipe[1]);
    return result;
  }
  const pid_t child = fork();
  if (child < 0) {
    result.launchError = std::string("fork failed: ") + std::strerror(errno);
    close(outputPipe[0]);
    close(outputPipe[1]);
    close(errorPipe[0]);
    close(errorPipe[1]);
    return result;
  }
  if (child == 0) {
    dup2(outputPipe[1], STDOUT_FILENO);
    dup2(errorPipe[1], STDERR_FILENO);
    close(outputPipe[0]);
    close(outputPipe[1]);
    close(errorPipe[0]);
    close(errorPipe[1]);
    std::vector<char *> argv;
    argv.reserve(arguments.size() + 1);
    for (const auto &argument : arguments)
      argv.push_back(const_cast<char *>(argument.c_str()));
    argv.push_back(nullptr);
    execvp(argv.front(), argv.data());
    const std::string message =
        std::string("exec failed: ") + std::strerror(errno) + "\n";
    (void)write(STDERR_FILENO, message.data(), message.size());
    _exit(127);
  }

  close(outputPipe[1]);
  close(errorPipe[1]);
  int outputFd = outputPipe[0];
  int errorFd = errorPipe[0];
  (void)fcntl(outputFd, F_SETFL, fcntl(outputFd, F_GETFL) | O_NONBLOCK);
  (void)fcntl(errorFd, F_SETFL, fcntl(errorFd, F_GETFL) | O_NONBLOCK);
  while (outputFd >= 0 || errorFd >= 0) {
    pollfd descriptors[2] = {{outputFd, POLLIN | POLLHUP, 0},
                             {errorFd, POLLIN | POLLHUP, 0}};
    const auto count = poll(descriptors, 2, -1);
    if (count < 0 && errno == EINTR)
      continue;
    if (count < 0)
      break;
    if (outputFd >= 0 && descriptors[0].revents != 0)
      drainFd(outputFd, result.output);
    if (errorFd >= 0 && descriptors[1].revents != 0)
      drainFd(errorFd, result.error);
  }
  int status = 0;
  while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
  }
  if (WIFEXITED(status))
    result.exitCode = WEXITSTATUS(status);
  else if (WIFSIGNALED(status))
    result.exitCode = 128 + WTERMSIG(status);
  return result;
}

std::optional<std::uint32_t> clangMajor(std::string_view version) {
  auto marker = version.find("clang version ");
  if (marker == std::string_view::npos)
    marker = version.find("clang-");
  if (marker == std::string_view::npos)
    return std::nullopt;
  marker += version.substr(marker, 6) == "clang-" ? 6 : 14;
  while (marker < version.size() &&
         !std::isdigit(static_cast<unsigned char>(version[marker])))
    ++marker;
  const auto begin = marker;
  while (marker < version.size() &&
         std::isdigit(static_cast<unsigned char>(version[marker])))
    ++marker;
  std::uint32_t result = 0;
  if (begin == marker ||
      std::from_chars(version.data() + begin, version.data() + marker, result)
              .ec != std::errc{})
    return std::nullopt;
  return result;
}

std::uint64_t unsignedValue(const Json *value) {
  if (value == nullptr || value->string() == nullptr)
    return 0;
  std::uint64_t result = 0;
  const auto &text = *value->string();
  if (std::from_chars(text.data(), text.data() + text.size(), result).ec !=
      std::errc{})
    return 0;
  return result;
}

CBindgenSourceLocation locationOf(const Json &node, std::string currentFile,
                                  std::string displayFile) {
  const Json *location = node.get("loc");
  if (location != nullptr) {
    if (!location->text("file").empty())
      currentFile = location->text("file");
    if (const auto *spelling = location->get("spellingLoc")) {
      if (!spelling->text("file").empty())
        currentFile = spelling->text("file");
      location = spelling;
    }
  }
  return {
      currentFile.empty() ? std::move(displayFile) : std::move(currentFile),
      unsignedValue(location == nullptr ? nullptr : location->get("line")),
      unsignedValue(location == nullptr ? nullptr : location->get("col")),
      unsignedValue(location == nullptr ? nullptr : location->get("offset"))};
}

std::string canonicalPath(const std::filesystem::path &path) {
  std::error_code error;
  auto value = std::filesystem::weakly_canonical(path, error);
  if (error)
    value = std::filesystem::absolute(path, error);
  return value.lexically_normal().string();
}

const Json::Array *children(const Json &node) {
  const auto *inner = node.get("inner");
  return inner == nullptr ? nullptr : inner->array();
}

std::string typeText(const Json &node, const std::set<std::string> &aliases) {
  const auto *type = node.get("type");
  if (type == nullptr)
    return {};
  const auto qualified = type->text("qualType");
  for (std::size_t cursor = 0; cursor < qualified.size();) {
    const auto ch = static_cast<unsigned char>(qualified[cursor]);
    if (std::isalnum(ch) == 0 && qualified[cursor] != '_') {
      ++cursor;
      continue;
    }
    const auto begin = cursor++;
    while (cursor < qualified.size()) {
      const auto next = static_cast<unsigned char>(qualified[cursor]);
      if (std::isalnum(next) == 0 && qualified[cursor] != '_')
        break;
      ++cursor;
    }
    if (aliases.contains(qualified.substr(begin, cursor - begin)))
      return qualified;
  }
  const auto desugared = type->text("desugaredQualType");
  return desugared.empty() ? qualified : desugared;
}

struct TypeFailure : std::runtime_error {
  using std::runtime_error::runtime_error;
};

using Tokens = std::vector<std::string>;

Tokens tokenizeType(std::string_view text) {
  Tokens result;
  for (std::size_t i = 0; i < text.size();) {
    const auto ch = static_cast<unsigned char>(text[i]);
    if (std::isspace(ch) != 0) {
      ++i;
      continue;
    }
    if (std::isalnum(ch) != 0 || text[i] == '_') {
      const auto begin = i++;
      while (i < text.size()) {
        const auto next = static_cast<unsigned char>(text[i]);
        if (std::isalnum(next) == 0 && text[i] != '_')
          break;
        ++i;
      }
      result.emplace_back(text.substr(begin, i - begin));
      continue;
    }
    if (i + 3 <= text.size() && text.substr(i, 3) == "...") {
      result.emplace_back("...");
      i += 3;
      continue;
    }
    if (std::string_view("*(),[]").find(text[i]) != std::string_view::npos) {
      result.emplace_back(1, text[i++]);
      continue;
    }
    throw TypeFailure("unsupported token in Clang type spelling '" +
                      std::string(text) + "'");
  }
  return result;
}

std::string joinGeneric(std::string_view name,
                        const std::vector<std::string> &arguments) {
  std::string result(name);
  result += '<';
  for (std::size_t i = 0; i < arguments.size(); ++i) {
    if (i != 0)
      result += ", ";
    result += arguments[i];
  }
  result += '>';
  return result;
}

class CTypeMapper {
public:
  CTypeMapper(std::set<std::string> aliases, std::string targetTriple)
      : aliases_(std::move(aliases)), target_(std::move(targetTriple)) {}

  std::string map(std::string_view type) const {
    const auto tokens = tokenizeType(type);
    if (tokens.empty())
      throw TypeFailure("empty Clang type spelling");
    return mapTokens(tokens);
  }

  struct FunctionType {
    std::string returnType;
    std::vector<std::string> parameters;
  };

  FunctionType function(std::string_view type) const {
    const auto tokens = tokenizeType(type);
    const auto open = firstTopLevel(tokens, "(");
    if (open == tokens.size())
      throw TypeFailure("Clang function declaration has no function type");
    const auto close = matching(tokens, open, "(", ")");
    if (close + 1 != tokens.size())
      throw TypeFailure("unsupported trailing function type qualifiers");
    FunctionType result;
    result.returnType = mapTokens(Tokens(
        tokens.begin(), tokens.begin() + static_cast<std::ptrdiff_t>(open)));
    result.parameters = mapParameterList(tokens, open + 1, close);
    return result;
  }

private:
  static std::size_t firstTopLevel(const Tokens &tokens,
                                   std::string_view wanted) {
    int paren = 0;
    int bracket = 0;
    for (std::size_t i = 0; i < tokens.size(); ++i) {
      if (tokens[i] == wanted && paren == 0 && bracket == 0)
        return i;
      if (tokens[i] == "(")
        ++paren;
      else if (tokens[i] == ")")
        --paren;
      else if (tokens[i] == "[")
        ++bracket;
      else if (tokens[i] == "]")
        --bracket;
    }
    return tokens.size();
  }

  static std::size_t matching(const Tokens &tokens, std::size_t open,
                              std::string_view left, std::string_view right) {
    int depth = 0;
    for (std::size_t i = open; i < tokens.size(); ++i) {
      if (tokens[i] == left)
        ++depth;
      else if (tokens[i] == right && --depth == 0)
        return i;
    }
    throw TypeFailure("unbalanced Clang type spelling");
  }

  std::vector<std::string> mapParameterList(const Tokens &tokens,
                                            std::size_t begin,
                                            std::size_t end) const {
    std::vector<std::string> result;
    std::size_t part = begin;
    int paren = 0;
    int bracket = 0;
    for (std::size_t i = begin; i <= end; ++i) {
      const bool boundary =
          i == end || (tokens[i] == "," && paren == 0 && bracket == 0);
      if (boundary) {
        Tokens item(tokens.begin() + static_cast<std::ptrdiff_t>(part),
                    tokens.begin() + static_cast<std::ptrdiff_t>(i));
        if (!item.empty()) {
          if (item.size() == 1 && item.front() == "...")
            throw TypeFailure("variadic C functions are unsupported");
          if (!(item.size() == 1 && item.front() == "void"))
            result.push_back(mapTokens(item));
        }
        part = i + 1;
        continue;
      }
      if (tokens[i] == "(")
        ++paren;
      else if (tokens[i] == ")")
        --paren;
      else if (tokens[i] == "[")
        ++bracket;
      else if (tokens[i] == "]")
        --bracket;
    }
    return result;
  }

  static bool qualifier(std::string_view token) {
    return token == "const" || token == "volatile" || token == "restrict" ||
           token == "_Nullable" || token == "_Nonnull" ||
           token == "_Null_unspecified";
  }

  std::string mapTokens(Tokens tokens) const {
    if (tokens.empty())
      throw TypeFailure("missing type");

    for (std::size_t i = 0; i + 3 < tokens.size(); ++i) {
      if (tokens[i] != "(" || tokens[i + 1] != "*")
        continue;
      std::size_t pointerClose = i + 2;
      while (pointerClose < tokens.size() && qualifier(tokens[pointerClose]))
        ++pointerClose;
      if (pointerClose >= tokens.size() || tokens[pointerClose] != ")" ||
          pointerClose + 1 >= tokens.size() || tokens[pointerClose + 1] != "(")
        continue;
      const auto parameterClose = matching(tokens, pointerClose + 1, "(", ")");
      if (parameterClose + 1 != tokens.size())
        throw TypeFailure("unsupported function pointer declarator");
      auto functionArguments =
          mapParameterList(tokens, pointerClose + 2, parameterClose);
      functionArguments.push_back(mapTokens(Tokens(
          tokens.begin(), tokens.begin() + static_cast<std::ptrdiff_t>(i))));
      return joinGeneric("CPointer", {joinGeneric("Fn", functionArguments)});
    }

    const auto functionOpen = firstTopLevel(tokens, "(");
    if (functionOpen != tokens.size()) {
      const auto functionClose = matching(tokens, functionOpen, "(", ")");
      if (functionClose + 1 != tokens.size())
        throw TypeFailure("unsupported function type declarator");
      auto functionArguments =
          mapParameterList(tokens, functionOpen + 1, functionClose);
      functionArguments.push_back(mapTokens(
          Tokens(tokens.begin(),
                 tokens.begin() + static_cast<std::ptrdiff_t>(functionOpen))));
      return joinGeneric("Fn", functionArguments);
    }

    const auto arrayOpen = firstTopLevel(tokens, "[");
    if (arrayOpen != tokens.size()) {
      auto result = mapTokens(
          Tokens(tokens.begin(),
                 tokens.begin() + static_cast<std::ptrdiff_t>(arrayOpen)));
      std::vector<std::string> dimensions;
      for (std::size_t cursor = arrayOpen; cursor < tokens.size();) {
        if (tokens[cursor++] != "[")
          throw TypeFailure("unsupported array type spelling");
        if (cursor >= tokens.size() || tokens[cursor] == "]")
          throw TypeFailure("flexible or incomplete C arrays are unsupported");
        const auto dimension = tokens[cursor++];
        if (cursor >= tokens.size() || tokens[cursor++] != "]" ||
            !std::all_of(dimension.begin(), dimension.end(), [](char ch) {
              return std::isdigit(static_cast<unsigned char>(ch)) != 0;
            }))
          throw TypeFailure("non-constant C array extent is unsupported");
        dimensions.push_back(dimension);
      }
      for (auto it = dimensions.rbegin(); it != dimensions.rend(); ++it)
        result = joinGeneric("CArray", {result, *it});
      return result;
    }

    const auto firstStar =
        std::find(tokens.begin(), tokens.end(), std::string("*"));
    if (firstStar != tokens.end()) {
      const auto starIndex =
          static_cast<std::size_t>(std::distance(tokens.begin(), firstStar));
      Tokens base(tokens.begin(), firstStar);
      bool pointeeConst =
          std::find(base.begin(), base.end(), "const") != base.end();
      base.erase(std::remove_if(base.begin(), base.end(), qualifier),
                 base.end());
      auto result = mapBase(base);
      std::size_t cursor = starIndex;
      while (cursor < tokens.size()) {
        if (tokens[cursor++] != "*")
          throw TypeFailure("unsupported pointer type spelling");
        result =
            joinGeneric(pointeeConst ? "CConstPointer" : "CPointer", {result});
        pointeeConst = false;
        while (cursor < tokens.size() && qualifier(tokens[cursor])) {
          if (tokens[cursor] == "const")
            pointeeConst = true;
          ++cursor;
        }
      }
      return result;
    }

    tokens.erase(std::remove_if(tokens.begin(), tokens.end(), qualifier),
                 tokens.end());
    return mapBase(tokens);
  }

  std::string mapBase(const Tokens &tokens) const {
    std::string key;
    for (const auto &token : tokens) {
      if (!key.empty())
        key += ' ';
      key += token;
    }
    if (aliases_.contains(key))
      return key;
    if (key == "void")
      return "Unit";
    if (key == "_Bool" || key == "bool")
      return "Bool";
    if (key == "char" || key == "signed char")
      return "I8";
    if (key == "unsigned char")
      return "U8";
    if (key == "short" || key == "short int" || key == "signed short" ||
        key == "signed short int")
      return "I16";
    if (key == "unsigned short" || key == "unsigned short int")
      return "U16";
    if (key == "int" || key == "signed" || key == "signed int")
      return "I32";
    if (key == "unsigned" || key == "unsigned int")
      return "U32";
    if (key == "long" || key == "long int" || key == "signed long" ||
        key == "signed long int")
      return longWidth() == 64 ? "I64" : "I32";
    if (key == "unsigned long" || key == "unsigned long int")
      return longWidth() == 64 ? "U64" : "U32";
    if (key == "long long" || key == "long long int" ||
        key == "signed long long" || key == "signed long long int")
      return "I64";
    if (key == "unsigned long long" || key == "unsigned long long int")
      return "U64";
    if (key == "float")
      return "F32";
    if (key == "double")
      return "F64";
    if (key.starts_with("struct "))
      return key.substr(7);
    if (key.starts_with("enum "))
      return key.substr(5);
    if (key.starts_with("union "))
      throw TypeFailure("C union types are unsupported");
    if (key == "long double")
      throw TypeFailure("C long double has no portable Zeno v1 ABI type");
    throw TypeFailure("unsupported Clang type '" + key + "'");
  }

  unsigned longWidth() const {
    std::string lower = target_;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](char ch) {
      return static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    });
    if (lower.find("windows") != std::string::npos ||
        lower.find("mingw") != std::string::npos ||
        lower.find("msvc") != std::string::npos)
      return 32;
    if (lower.find("x86_64") != std::string::npos ||
        lower.find("aarch64") != std::string::npos ||
        lower.find("arm64") != std::string::npos ||
        lower.find("ppc64") != std::string::npos ||
        lower.find("riscv64") != std::string::npos)
      return 64;
    return 32;
  }

  std::set<std::string> aliases_;
  std::string target_;
};

struct TopLevelNode {
  const Json *node = nullptr;
  CBindgenSourceLocation location;
};

std::optional<std::string> ownedTagId(const Json &node) {
  const auto *items = children(node);
  if (items == nullptr)
    return std::nullopt;
  for (const auto &item : *items) {
    const auto *tag = item.get("ownedTagDecl");
    if (tag != nullptr && !tag->text("id").empty())
      return tag->text("id");
  }
  return std::nullopt;
}

std::optional<std::string> constantValue(const Json &node) {
  if (!node.text("value").empty())
    return node.text("value");
  const auto *items = children(node);
  if (items == nullptr)
    return std::nullopt;
  for (const auto &item : *items) {
    if (const auto value = constantValue(item))
      return value;
  }
  return std::nullopt;
}

std::string incrementDecimal(std::string value) {
  if (value.empty())
    return "0";
  if (value.front() == '-') {
    std::string magnitude = value.substr(1);
    std::size_t cursor = magnitude.size();
    while (cursor > 0 && magnitude[cursor - 1] == '0') {
      magnitude[cursor - 1] = '9';
      --cursor;
    }
    if (cursor > 0)
      --magnitude[cursor - 1];
    const auto first = magnitude.find_first_not_of('0');
    if (first == std::string::npos)
      return "0";
    magnitude.erase(0, first);
    return magnitude == "0" ? "0" : "-" + magnitude;
  }
  std::size_t cursor = value.size();
  while (cursor > 0 && value[cursor - 1] == '9') {
    value[cursor - 1] = '0';
    --cursor;
  }
  if (cursor == 0)
    value.insert(value.begin(), '1');
  else
    ++value[cursor - 1];
  return value;
}

class Generator {
public:
  Generator(const Json &root, std::string inputPath, std::string displayPath,
            const CBindgenOptions &options, std::string target)
      : inputPath_(std::move(inputPath)), displayPath_(std::move(displayPath)),
        options_(options), target_(std::move(target)) {
    collect(root);
  }

  CBindgenResult generate() {
    collectAliases();
    CTypeMapper mapper(aliases_, target_);
    std::vector<std::string> declarations;
    std::set<std::string> emittedAggregates;
    for (const auto &entry : nodes_) {
      const auto &node = *entry.node;
      const auto kind = node.text("kind");
      try {
        if (kind == "RecordDecl") {
          emitRecord(node, entry.location, mapper, emittedAggregates,
                     declarations);
        } else if (kind == "EnumDecl") {
          emitEnum(node, entry.location, emittedAggregates, declarations);
        } else if (kind == "TypedefDecl") {
          emitTypedef(node, entry.location, mapper, declarations);
        } else if (kind == "FunctionDecl") {
          emitFunction(node, entry.location, mapper, declarations);
        } else if (kind == "EmptyDecl") {
          continue;
        } else {
          diagnose(CBindgenDiagnosticCode::UnsupportedDeclaration,
                   entry.location,
                   "unsupported top-level C declaration '" + kind + "'");
        }
      } catch (const TypeFailure &failure) {
        diagnose(CBindgenDiagnosticCode::UnsupportedType, entry.location,
                 failure.what());
      }
    }
    if (!result_.diagnostics.empty())
      return result_;

    std::ostringstream source;
    source << "module " << options_.moduleName << ";\n\n"
           << "// Generated from Clang AST JSON. C ABI helper types are "
              "provided by core.ffi.\n";
    for (std::size_t i = 0; i < declarations.size(); ++i) {
      if (i != 0)
        source << '\n';
      source << declarations[i];
    }
    result_.source = source.str();
    return result_;
  }

private:
  void collect(const Json &root) {
    const auto *items = children(root);
    if (root.text("kind") != "TranslationUnitDecl" || items == nullptr) {
      diagnose(CBindgenDiagnosticCode::InvalidAstJson, {},
               "Clang JSON root is not a TranslationUnitDecl");
      return;
    }
    std::string currentFile;
    for (const auto &item : *items) {
      if (item.flag("isImplicit"))
        continue;
      const auto location = locationOf(item, currentFile, displayPath_);
      const auto *rawLocation = item.get("loc");
      if (rawLocation != nullptr && !rawLocation->text("file").empty())
        currentFile = rawLocation->text("file");
      if (location.file.empty() || canonicalPath(location.file) != inputPath_)
        continue;
      auto displayLocation = location;
      displayLocation.file = displayPath_;
      nodes_.push_back({&item, std::move(displayLocation)});
    }
    std::stable_sort(nodes_.begin(), nodes_.end(),
                     [](const TopLevelNode &left, const TopLevelNode &right) {
                       return left.location.offset < right.location.offset;
                     });
  }

  void collectAliases() {
    for (const auto &entry : nodes_) {
      if (entry.node->text("kind") != "TypedefDecl")
        continue;
      const auto name = entry.node->text("name");
      if (!name.empty())
        aliases_.insert(name);
      if (const auto tag = ownedTagId(*entry.node))
        anonymousNames_[*tag] = name;
    }
  }

  std::string aggregateName(const Json &node) const {
    const auto name = node.text("name");
    if (!name.empty())
      return name;
    const auto found = anonymousNames_.find(node.text("id"));
    return found == anonymousNames_.end() ? std::string{} : found->second;
  }

  void emitRecord(const Json &node, const CBindgenSourceLocation &location,
                  const CTypeMapper &mapper,
                  std::set<std::string> &emittedAggregates,
                  std::vector<std::string> &output) {
    if (node.text("tagUsed") == "union")
      throw TypeFailure("C unions are unsupported");
    if (node.text("tagUsed") != "struct")
      return;
    const auto name = aggregateName(node);
    if (name.empty()) {
      diagnose(CBindgenDiagnosticCode::InvalidDeclaration, location,
               "anonymous C struct is not owned by a typedef");
      return;
    }
    if (!node.flag("completeDefinition"))
      return;
    if (!emittedAggregates.insert("struct:" + name).second)
      return;
    std::ostringstream declaration;
    declaration << "@layout(C)\npub struct " << name << " {\n";
    const auto *fields = children(node);
    if (fields != nullptr) {
      for (const auto &field : *fields) {
        if (field.text("kind") != "FieldDecl")
          continue;
        const auto fieldLocation =
            locationOf(field, location.file, location.file);
        if (field.flag("isBitfield")) {
          diagnose(CBindgenDiagnosticCode::UnsupportedDeclaration,
                   fieldLocation, "C bitfields are unsupported");
          continue;
        }
        const auto fieldName = field.text("name");
        if (fieldName.empty()) {
          diagnose(CBindgenDiagnosticCode::InvalidDeclaration, fieldLocation,
                   "anonymous C struct fields are unsupported");
          continue;
        }
        try {
          declaration << "    pub " << fieldName << ": "
                      << mapper.map(typeText(field, aliases_)) << ",\n";
        } catch (const TypeFailure &failure) {
          diagnose(CBindgenDiagnosticCode::UnsupportedType, fieldLocation,
                   failure.what());
        }
      }
    }
    declaration << "}\n";
    output.push_back(declaration.str());
  }

  void emitEnum(const Json &node, const CBindgenSourceLocation &location,
                std::set<std::string> &emittedAggregates,
                std::vector<std::string> &output) {
    const auto name = aggregateName(node);
    if (name.empty()) {
      diagnose(CBindgenDiagnosticCode::InvalidDeclaration, location,
               "anonymous C enum is not owned by a typedef");
      return;
    }
    if (!emittedAggregates.insert("enum:" + name).second)
      return;
    std::string underlying = "I32";
    if (const auto *fixed = node.get("fixedUnderlyingType")) {
      try {
        CTypeMapper mapper(aliases_, target_);
        underlying = mapper.map(fixed->text("qualType"));
      } catch (const TypeFailure &failure) {
        diagnose(CBindgenDiagnosticCode::UnsupportedType, location,
                 failure.what());
        return;
      }
    }
    std::ostringstream declaration;
    declaration << "pub type " << name << " = " << underlying << ";\n";
    std::string next = "0";
    const auto *constants = children(node);
    if (constants != nullptr) {
      for (const auto &constant : *constants) {
        if (constant.text("kind") != "EnumConstantDecl")
          continue;
        const auto value = constantValue(constant).value_or(next);
        declaration << "pub const " << constant.text("name") << ": " << name
                    << " = " << value << ";\n";
        next = incrementDecimal(value);
      }
    }
    output.push_back(declaration.str());
  }

  void emitTypedef(const Json &node, const CBindgenSourceLocation &location,
                   const CTypeMapper &mapper,
                   std::vector<std::string> &output) {
    const auto name = node.text("name");
    if (name.empty()) {
      diagnose(CBindgenDiagnosticCode::InvalidDeclaration, location,
               "C typedef has no name");
      return;
    }
    if (ownedTagId(node).has_value())
      return;
    auto underlying = typeText(node, {});
    if (underlying == "struct " + name || underlying == "enum " + name)
      return;
    output.push_back("pub type " + name + " = " + mapper.map(underlying) +
                     ";\n");
  }

  void emitFunction(const Json &node, const CBindgenSourceLocation &location,
                    const CTypeMapper &mapper,
                    std::vector<std::string> &output) {
    if (node.flag("variadic"))
      throw TypeFailure("variadic C functions are unsupported");
    if (node.text("storageClass") == "static") {
      diagnose(CBindgenDiagnosticCode::UnsupportedDeclaration, location,
               "static C functions do not have an external ABI declaration");
      return;
    }
    const auto name = node.text("name");
    if (name.empty()) {
      diagnose(CBindgenDiagnosticCode::InvalidDeclaration, location,
               "C function has no ABI name");
      return;
    }
    if (const auto *items = children(node)) {
      if (std::any_of(items->begin(), items->end(), [](const Json &item) {
            return item.text("kind") == "AsmLabelAttr";
          })) {
        diagnose(CBindgenDiagnosticCode::UnsupportedDeclaration, location,
                 "explicit C asm labels cannot be represented by Zeno extern "
                 "declarations");
        return;
      }
    }
    const auto functionType = mapper.function(typeText(node, aliases_));
    std::ostringstream declaration;
    declaration << "trust extern \"C\" fn " << name << '(';
    std::size_t parameterIndex = 0;
    const auto *items = children(node);
    if (items != nullptr) {
      for (const auto &parameter : *items) {
        if (parameter.text("kind") != "ParmVarDecl")
          continue;
        if (parameterIndex != 0)
          declaration << ", ";
        auto parameterName = parameter.text("name");
        if (parameterName.empty())
          parameterName = "arg" + std::to_string(parameterIndex);
        try {
          declaration << parameterName << ": "
                      << mapper.map(typeText(parameter, aliases_));
        } catch (const TypeFailure &failure) {
          diagnose(CBindgenDiagnosticCode::UnsupportedType,
                   locationOf(parameter, location.file, location.file),
                   failure.what());
        }
        ++parameterIndex;
      }
    }
    if (parameterIndex != functionType.parameters.size()) {
      diagnose(CBindgenDiagnosticCode::InvalidDeclaration, location,
               "Clang function type and parameter declarations disagree");
      return;
    }
    declaration << ')';
    if (functionType.returnType != "Unit")
      declaration << " -> " << functionType.returnType;
    declaration << ";\n";
    output.push_back(declaration.str());
  }

  void diagnose(CBindgenDiagnosticCode code, CBindgenSourceLocation location,
                std::string message) {
    if (location.file.empty())
      location.file = displayPath_;
    result_.diagnostics.push_back(
        {code, std::move(location), std::move(message)});
  }

  std::string inputPath_;
  std::string displayPath_;
  const CBindgenOptions &options_;
  std::string target_;
  std::vector<TopLevelNode> nodes_;
  std::set<std::string> aliases_;
  std::map<std::string, std::string> anonymousNames_;
  CBindgenResult result_;
};

class TemporaryHeader {
public:
  explicit TemporaryHeader(const std::string &contents) {
    std::string pattern = "/tmp/zeno-bindgen-XXXXXX.h";
    std::vector<char> writable(pattern.begin(), pattern.end());
    writable.push_back('\0');
    const int fd = mkstemps(writable.data(), 2);
    if (fd < 0)
      throw std::runtime_error(std::string("mkstemps failed: ") +
                               std::strerror(errno));
    path_ = writable.data();
    std::size_t written = 0;
    while (written < contents.size()) {
      const auto count =
          write(fd, contents.data() + written, contents.size() - written);
      if (count < 0 && errno == EINTR)
        continue;
      if (count <= 0) {
        const auto message =
            std::string("write failed: ") + std::strerror(errno);
        close(fd);
        unlink(path_.c_str());
        throw std::runtime_error(message);
      }
      written += static_cast<std::size_t>(count);
    }
    if (close(fd) != 0) {
      unlink(path_.c_str());
      throw std::runtime_error(std::string("close failed: ") +
                               std::strerror(errno));
    }
  }

  ~TemporaryHeader() {
    if (!path_.empty())
      unlink(path_.c_str());
  }

  TemporaryHeader(const TemporaryHeader &) = delete;
  TemporaryHeader &operator=(const TemporaryHeader &) = delete;

  [[nodiscard]] const std::filesystem::path &path() const { return path_; }

private:
  std::filesystem::path path_;
};

CBindgenResult bindgenPath(const std::filesystem::path &headerPath,
                           std::string displayPath, CBindgenOptions options) {
  CBindgenResult result;
  if (options.clangPath.empty())
    options.clangPath = ZENO_LLVM_CLANG;

  const auto version = runProcess({options.clangPath, "--version"});
  if (version.exitCode == 127 || !version.launchError.empty()) {
    result.diagnostics.push_back(
        {CBindgenDiagnosticCode::ClangNotFound,
         {displayPath, 0, 0, 0},
         version.launchError.empty() ? version.error : version.launchError});
    return result;
  }
  const auto major = clangMajor(version.output + version.error);
  if (version.exitCode != 0 || !major.has_value() ||
      (options.requiredClangMajor != 0 &&
       *major != options.requiredClangMajor)) {
    result.diagnostics.push_back(
        {CBindgenDiagnosticCode::UnsupportedClangVersion,
         {displayPath, 0, 0, 0},
         "zeno bindgen c requires Clang " +
             std::to_string(options.requiredClangMajor) +
             ".x; compiler reported: " + version.output + version.error});
    return result;
  }

  std::vector<std::string> arguments = {options.clangPath,
                                        "-x",
                                        "c",
                                        "-std=" + options.languageStandard,
                                        "-fsyntax-only",
                                        "-Xclang",
                                        "-ast-dump=json"};
  if (!options.targetTriple.empty()) {
    arguments.push_back("-target");
    arguments.push_back(options.targetTriple);
  }
  for (const auto &path : options.includePaths) {
    arguments.push_back("-I");
    arguments.push_back(path.string());
  }
  for (const auto &definition : options.definitions)
    arguments.push_back("-D" + definition);
  arguments.insert(arguments.end(), options.clangArguments.begin(),
                   options.clangArguments.end());
  arguments.push_back(headerPath.string());

  const auto clang = runProcess(arguments);
  if (!clang.launchError.empty() || clang.exitCode != 0) {
    result.diagnostics.push_back(
        {clang.exitCode == 127 ? CBindgenDiagnosticCode::ClangNotFound
                               : CBindgenDiagnosticCode::ClangFailed,
         {displayPath, 0, 0, 0},
         clang.launchError.empty() ? clang.error : clang.launchError});
    return result;
  }

  try {
    const auto root = JsonParser(clang.output).parse();
    auto target = options.targetTriple;
    if (target.empty()) {
      const auto machine = runProcess({options.clangPath, "-dumpmachine"});
      if (machine.exitCode == 0) {
        target = machine.output;
        while (!target.empty() &&
               std::isspace(static_cast<unsigned char>(target.back())) != 0)
          target.pop_back();
      }
    }
    return Generator(root, canonicalPath(headerPath), std::move(displayPath),
                     options, std::move(target))
        .generate();
  } catch (const std::exception &error) {
    result.diagnostics.push_back({CBindgenDiagnosticCode::InvalidAstJson,
                                  {displayPath, 0, 0, 0},
                                  error.what()});
    return result;
  }
}

} // namespace

CBindgenResult bindgenCHeaderText(const std::string &headerText,
                                  const std::filesystem::path &virtualPath,
                                  CBindgenOptions options) {
  try {
    TemporaryHeader header(headerText);
    return bindgenPath(header.path(), virtualPath.string(), std::move(options));
  } catch (const std::exception &error) {
    return {{},
            {{CBindgenDiagnosticCode::IoError,
              {virtualPath.string(), 0, 0, 0},
              error.what()}}};
  }
}

CBindgenResult bindgenCHeaderFile(const std::filesystem::path &headerPath,
                                  CBindgenOptions options) {
  std::ifstream input(headerPath, std::ios::binary);
  if (!input)
    return {{},
            {{CBindgenDiagnosticCode::IoError,
              {headerPath.string(), 0, 0, 0},
              "cannot read C header"}}};
  return bindgenPath(headerPath, headerPath.string(), std::move(options));
}

} // namespace zeno::stage0
