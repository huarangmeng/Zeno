#pragma once

#include "frontend_bridge.h"

namespace zeno::stage0 {

// Contract entry point implemented in name_resolver.cpp:
//   ResolvePackageResult loadAndResolvePackage(const SourceCompileRequest &);
//
// It loads sources through module_loader, resolves `use` imports and module
// scopes, validates visibility (E0201-E0203), detects file import cycles
// (E0103), indexes implementations and resolves enum shorthand members.

} // namespace zeno::stage0
