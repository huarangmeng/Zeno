#pragma once

#include "frontend_bridge.h"

#include <filesystem>
#include <string>
#include <vector>

namespace zeno::stage0 {

// `Zeno.api` is a deterministic, line-oriented text file:
//
//   zeno-api 1
//   package "app"
//
//   item "app.alpha" {
//     kind "function"
//     signature "pub fun alpha() -> I32"
//     view "owned"
//     effects ["Alloc", "IO"]
//     contracts ["@Requires(x > 0)"]
//   }
//
// Items are sorted by symbol, effects and contracts keep their canonical
// order from the frontend, and source locations are intentionally omitted so
// moving or reformatting declarations does not invalidate the file.
// The contract functions formatPublicApi / comparePublicApiFile /
// writePublicApiFile live in frontend_bridge.h.

// Deterministic human-readable change lines comparing the committed file with
// the freshly computed summary, e.g. "+ app.added", "- app.removed",
// "~ app.changed: signature, effects".
[[nodiscard]] std::vector<std::string>
describePublicApiChanges(const std::filesystem::path &apiFile,
                         const PublicApiSummary &summary);

} // namespace zeno::stage0
