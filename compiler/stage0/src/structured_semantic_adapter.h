#pragma once

#include "llvm_lowering.h"
#include "structured_mir.h"

#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace zeno::stage0::semantic {

enum class StructuredSemanticAdapterDiagnosticCode : std::uint8_t {
  InvalidConfiguration,
  DuplicateSymbol,
  InvalidFunction,
  InvalidBasicBlock,
  InvalidOperand,
  InvalidInstruction,
  InvalidCall,
  UnsupportedInstruction,
  InvalidControlFlow,
  SemanticIrRejected,
};

struct StructuredSemanticAdapterDiagnostic {
  StructuredSemanticAdapterDiagnosticCode code =
      StructuredSemanticAdapterDiagnosticCode::InvalidInstruction;
  std::string function;
  std::string block;
  std::string message;

  auto operator<=>(const StructuredSemanticAdapterDiagnostic &) const = default;
};

struct StructuredSemanticGoto {
  std::string function;
  std::string block;
  std::string target;

  auto operator<=>(const StructuredSemanticGoto &) const = default;
};

struct StructuredSemanticSwitchCase {
  std::int32_t value = 0;
  std::string target;

  auto operator<=>(const StructuredSemanticSwitchCase &) const = default;
};

struct StructuredSemanticSwitch {
  std::string function;
  std::string block;
  StructuredMirOperand discriminant;
  std::vector<StructuredSemanticSwitchCase> cases;
  std::string otherwise;

  auto operator<=>(const StructuredSemanticSwitch &) const = default;
};

using StructuredSemanticControlFlow =
    std::variant<StructuredSemanticGoto, StructuredSemanticSwitch>;

struct StructuredSemanticAdapterOptions {
  SourceSpan span;
  SymbolPath modulePath;
  std::vector<StructuredSemanticControlFlow> controlFlow;
  std::vector<std::string> cAbiFunctions;
};

struct StructuredSemanticAdapterResult {
  std::optional<SemanticIrModule> module;
  std::vector<StructuredSemanticAdapterDiagnostic> diagnostics;

  [[nodiscard]] bool accepted() const {
    return module.has_value() && diagnostics.empty();
  }
};

// Structured MIR currently has only a return terminator. Explicit goto/switch
// records in options replace that return for the named source block.
[[nodiscard]] StructuredSemanticAdapterResult
adaptStructuredMirToSemantic(const StructuredMirModule &module,
                             const StructuredSemanticAdapterOptions &options);

struct StructuredVerifiedLlvmResult {
  std::optional<SemanticIrModule> module;
  std::string ir;
  std::vector<StructuredSemanticAdapterDiagnostic> adapterDiagnostics;
  std::vector<LlvmLoweringDiagnostic> llvmDiagnostics;

  [[nodiscard]] bool accepted() const {
    return module.has_value() && !ir.empty() && adapterDiagnostics.empty() &&
           llvmDiagnostics.empty();
  }
};

// This entry point never invokes LLVM lowering unless the adapted semantic IR
// passes verifySemanticIr. LLVM lowering then repeats that verification.
[[nodiscard]] StructuredVerifiedLlvmResult lowerStructuredMirToVerifiedLlvm(
    const StructuredMirModule &module,
    const StructuredSemanticAdapterOptions &options);

} // namespace zeno::stage0::semantic
