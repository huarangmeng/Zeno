#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace zeno::stage0 {

enum class CBindgenDiagnosticCode : std::uint8_t {
  IoError,
  ClangNotFound,
  UnsupportedClangVersion,
  ClangFailed,
  InvalidAstJson,
  InvalidDeclaration,
  UnsupportedDeclaration,
  UnsupportedType,
};

struct CBindgenSourceLocation {
  std::string file;
  std::uint64_t line = 0;
  std::uint64_t column = 0;
  std::uint64_t offset = 0;

  bool operator==(const CBindgenSourceLocation &) const = default;
};

struct CBindgenDiagnostic {
  CBindgenDiagnosticCode code = CBindgenDiagnosticCode::InvalidDeclaration;
  CBindgenSourceLocation location;
  std::string message;

  bool operator==(const CBindgenDiagnostic &) const = default;
};

struct CBindgenOptions {
  std::string clangPath;
  std::string moduleName = "bindings.raw";
  std::string targetTriple;
  std::string languageStandard = "c17";
  std::vector<std::filesystem::path> includePaths;
  std::vector<std::string> definitions;
  std::vector<std::string> clangArguments;
  std::uint32_t requiredClangMajor = 21;
};

struct CBindgenResult {
  std::string source;
  std::vector<CBindgenDiagnostic> diagnostics;

  [[nodiscard]] bool succeeded() const {
    return !source.empty() && diagnostics.empty();
  }
};

// C source is always parsed by Clang. The implementation consumes Clang's AST
// JSON and never scans C declarations with regular expressions.
[[nodiscard]] CBindgenResult
bindgenCHeaderText(const std::string &headerText,
                   const std::filesystem::path &virtualPath,
                   CBindgenOptions options = {});

[[nodiscard]] CBindgenResult
bindgenCHeaderFile(const std::filesystem::path &headerPath,
                   CBindgenOptions options = {});

} // namespace zeno::stage0
