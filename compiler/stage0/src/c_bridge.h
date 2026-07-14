#pragma once

#include "mir.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace zeno::stage0::cbridge {

enum class CBridgeScalar : std::uint8_t {
  Bool,
  I8,
  U8,
  I16,
  U16,
  I32,
  U32,
  I64,
  U64,
  ISize,
  USize,
  F32,
  F64,
  CChar,
  RawPointer,
};

enum class CBridgeTypeKind : std::uint8_t {
  Unit,
  Scalar,
  ArraySlice,
  StringSlice,
  Option,
  Result,
  Unsupported,
};

// A structured bridge type. `arguments` contains the ArraySlice element,
// Option payload, or Result ok/error payloads. It is never populated by
// parsing source text.
struct CBridgeType {
  CBridgeTypeKind kind = CBridgeTypeKind::Unsupported;
  CBridgeScalar scalar = CBridgeScalar::I32;
  bool mutableAccess = false;
  std::vector<CBridgeType> arguments;
  std::string unsupportedName;

  [[nodiscard]] static CBridgeType unit();
  [[nodiscard]] static CBridgeType scalarType(CBridgeScalar scalar);
  [[nodiscard]] static CBridgeType arraySlice(CBridgeType element,
                                              bool mutableAccess = false);
  [[nodiscard]] static CBridgeType stringSlice();
  [[nodiscard]] static CBridgeType option(CBridgeType payload);
  [[nodiscard]] static CBridgeType result(CBridgeType ok, CBridgeType error);
  [[nodiscard]] static CBridgeType unsupported(std::string name);
};

struct CBridgeParameter {
  std::string name;
  CBridgeType type;
};

struct CBridgeSignature {
  // The implementation symbol uses the Zeno ABI described below. The exported
  // symbol is the C ABI thunk name and is supplied verbatim by the caller after
  // identifier validation.
  std::string implementationSymbol;
  std::string exportedSymbol;
  std::vector<CBridgeParameter> parameters;
  CBridgeType result = CBridgeType::unit();
};

struct CBridgeOptions {
  // Stage0 supports the hosted 32-bit and 64-bit size ABIs. This controls
  // ISize/USize and slice lengths in the emitted LLVM types.
  std::uint16_t pointerBitWidth = 64;

  // Standalone thunk modules need a declaration for the Zeno implementation.
  // Production artifact merging disables it because the definition is already
  // present in the verified semantic LLVM module.
  bool emitImplementationDeclaration = true;
};

enum class CBridgeDiagnosticCode : std::uint8_t {
  InvalidExportedSymbol,
  InvalidImplementationSymbol,
  RecursiveSymbol,
  InvalidParameterName,
  DuplicateParameterName,
  InvalidTypeShape,
  UnsupportedParameterType,
  UnsupportedReturnType,
  UnsupportedTarget,
  MissingSemanticDeclaration,
  MissingSemanticImplementation,
  GenericSemanticFunction,
  UnsupportedSemanticType,
  DuplicateSemanticExport,
};

struct CBridgeDiagnostic {
  CBridgeDiagnosticCode code = CBridgeDiagnosticCode::InvalidTypeShape;
  std::string subject;
  std::string message;
};

struct CBridgeThunkResult {
  std::string llvmIr;
  std::vector<CBridgeDiagnostic> diagnostics;

  [[nodiscard]] bool accepted() const {
    return diagnostics.empty() && !llvmIr.empty();
  }
};

// C ABI lowering:
// - C-compatible scalar parameters and returns stay scalar.
// - ArraySlice<T> and StringSlice parameters expand to `(ptr, usize len)`.
// - Option<T> returns through `ptr out`, whose pointee is `{ i8 tag, T }`.
// - Result<T, E> returns through `ptr out`, whose pointee is
//   `{ i8 tag, T ok, E error }`.
// Tag 1 means Some/Ok and tag 0 means None/Err. Only the active Result payload
// is written. The implementation ABI uses `{ ptr, usize }` slice values and
// i1-tagged aggregate returns.
[[nodiscard]] CBridgeThunkResult
generateCBridgeThunk(const CBridgeSignature &signature,
                     const CBridgeOptions &options = {});

struct CBridgeModuleResult {
  std::string llvmIr;
  std::vector<CBridgeDiagnostic> diagnostics;
  std::size_t thunkCount = 0;

  [[nodiscard]] bool accepted() const { return diagnostics.empty(); }
};

// Selects defined, monomorphic HirAbi::C functions from a verified,
// monomorphized semantic module and lowers their structured HIR signatures.
// Scalar-only definitions whose LLVM symbol is already their C export need no
// thunk. Any unsupported export rejects the complete module bridge so callers
// cannot accidentally publish a partial ABI.
[[nodiscard]] CBridgeModuleResult
generateCBridgeThunks(const semantic::SemanticIrModule &module,
                      const CBridgeOptions &options = {});

} // namespace zeno::stage0::cbridge
