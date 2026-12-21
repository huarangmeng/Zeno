#pragma once

#include "source_ast.h"

#include <string>
#include <string_view>
#include <vector>

namespace zeno::stage0::frontend {

struct ParseResult {
  SourceFile file;
  std::vector<SyntaxDiagnostic> diagnostics;

  [[nodiscard]] bool accepted() const { return diagnostics.empty(); }
};

[[nodiscard]] ParseResult parseSource(const std::string &file,
                                      std::string_view source);

} // namespace zeno::stage0::frontend
