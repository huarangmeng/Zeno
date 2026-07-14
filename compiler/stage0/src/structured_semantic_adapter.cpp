#include "structured_semantic_adapter.h"

#include <algorithm>
#include <map>
#include <set>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>

namespace zeno::stage0::semantic {
namespace {

template <typename... Ts> struct Overloaded : Ts... {
  using Ts::operator()...;
};
template <typename... Ts> Overloaded(Ts...) -> Overloaded<Ts...>;

constexpr HirTypeId i32Type{0};

struct FunctionState {
  const StructuredMirFunction *source = nullptr;
  MirFunction target;
  HirFunctionId hirId;
  std::unordered_map<std::string, MirLocalId> parameters;
  std::map<std::size_t, MirLocalId> temporaries;
  std::map<std::size_t, MirLocalId> locals;
  std::map<std::size_t, StructuredMirLocal> localDefinitions;
  std::unordered_map<std::string, MirBasicBlockId> blocks;
};

class Adapter {
public:
  Adapter(const StructuredMirModule &source,
          const StructuredSemanticAdapterOptions &options)
      : source_(source), options_(options) {}

  StructuredSemanticAdapterResult run() {
    validateConfiguration();
    indexControlFlow();
    indexFunctions();
    if (!diagnostics_.empty())
      return rejected();

    SemanticIrModule module;
    module.hir.span = options_.span;
    module.hir.path = options_.modulePath;
    module.mir.span = options_.span;
    module.mir.path = options_.modulePath;
    module.hir.types.push_back(
        {i32Type, options_.span, HirPrimitiveType{HirPrimitiveKind::I32}});

    for (std::size_t index = 0; index < source_.functions.size(); ++index)
      lowerFunction(source_.functions[index], index, module);

    validateUnusedControlFlow();
    if (!diagnostics_.empty())
      return rejected();

    const SemanticIrVerification verification = verifySemanticIr(module);
    for (const auto &issue : verification.issues) {
      diagnose(StructuredSemanticAdapterDiagnosticCode::SemanticIrRejected,
               {}, {}, "adapted semantic IR was rejected: " + issue.message);
    }
    if (!diagnostics_.empty())
      return rejected();
    return {std::move(module), {}};
  }

private:
  const StructuredMirModule &source_;
  const StructuredSemanticAdapterOptions &options_;
  std::vector<StructuredSemanticAdapterDiagnostic> diagnostics_;
  std::map<std::pair<std::string, std::string>,
           const StructuredSemanticControlFlow *>
      controlFlow_;
  std::set<std::pair<std::string, std::string>> usedControlFlow_;
  std::set<std::string> functionNames_;

  StructuredSemanticAdapterResult rejected() {
    return {std::nullopt, std::move(diagnostics_)};
  }

  void diagnose(StructuredSemanticAdapterDiagnosticCode code,
                std::string function, std::string block,
                std::string message) {
    diagnostics_.push_back(
        {code, std::move(function), std::move(block), std::move(message)});
  }

  void validateConfiguration() {
    if (!options_.span.valid())
      diagnose(StructuredSemanticAdapterDiagnosticCode::InvalidConfiguration,
               {}, {}, "adapter source span is incomplete");
    if (options_.modulePath.segments.empty())
      diagnose(StructuredSemanticAdapterDiagnosticCode::InvalidConfiguration,
               {}, {}, "adapter module path is empty");
    if (source_.functions.empty())
      diagnose(StructuredSemanticAdapterDiagnosticCode::InvalidConfiguration,
               {}, {}, "structured MIR module has no functions");
  }

  static std::pair<std::string, std::string>
  controlFlowKey(const StructuredSemanticControlFlow &flow) {
    return std::visit(
        [](const auto &value) {
          return std::pair{value.function, value.block};
        },
        flow);
  }

  void indexControlFlow() {
    for (const auto &flow : options_.controlFlow) {
      const auto key = controlFlowKey(flow);
      if (key.first.empty() || key.second.empty()) {
        diagnose(StructuredSemanticAdapterDiagnosticCode::InvalidControlFlow,
                 key.first, key.second,
                 "control-flow function and block names must be non-empty");
      } else if (!controlFlow_.emplace(key, &flow).second) {
        diagnose(StructuredSemanticAdapterDiagnosticCode::InvalidControlFlow,
                 key.first, key.second,
                 "basic block has more than one control-flow override");
      }
    }
  }

  void indexFunctions() {
    for (const auto &function : source_.functions) {
      if (function.name.empty()) {
        diagnose(StructuredSemanticAdapterDiagnosticCode::InvalidFunction, {},
                 {}, "structured MIR function name is empty");
      } else if (!functionNames_.insert(function.name).second) {
        diagnose(StructuredSemanticAdapterDiagnosticCode::DuplicateSymbol,
                 function.name, {}, "duplicate structured MIR function name");
      }
    }
  }

  static std::vector<StructuredMirInstruction>
  instructionStream(const StructuredMirBasicBlock &block) {
    if (!block.instructions.empty())
      return block.instructions;
    std::vector<StructuredMirInstruction> result;
    result.reserve(block.statements.size());
    for (const auto &statement : block.statements)
      result.emplace_back(statement);
    return result;
  }

  void validateStatementViews(const StructuredMirFunction &function,
                              const StructuredMirBasicBlock &block) {
    if (block.instructions.empty() || block.statements.empty())
      return;
    std::vector<StructuredMirStatement> projected;
    for (const auto &instruction : block.instructions) {
      if (const auto *statement =
              std::get_if<StructuredMirStatement>(&instruction))
        projected.push_back(*statement);
    }
    if (projected != block.statements)
      diagnose(StructuredSemanticAdapterDiagnosticCode::InvalidInstruction,
               function.name, block.name,
               "structured MIR statement and instruction views disagree");
  }

  void collectDefinitions(FunctionState &state) {
    std::set<std::size_t> temporaryDefinitions;
    std::set<std::size_t> localBindings;
    for (const auto &block : state.source->blocks) {
      validateStatementViews(*state.source, block);
      for (const auto &instruction : instructionStream(block)) {
        std::visit(
            Overloaded{
                [&](const StructuredMirStatement &value) {
                  if (!temporaryDefinitions.insert(value.destination.index)
                           .second)
                    diagnose(StructuredSemanticAdapterDiagnosticCode::
                                 InvalidInstruction,
                             state.source->name, block.name,
                             "temporary %t" +
                                 std::to_string(value.destination.index) +
                                 " is defined more than once");
                },
                [&](const StructuredMirLocalBinding &value) {
                  if (!localBindings.insert(value.local.index).second)
                    diagnose(StructuredSemanticAdapterDiagnosticCode::
                                 InvalidInstruction,
                             state.source->name, block.name,
                             "local #" + std::to_string(value.local.index) +
                                 " is bound more than once");
                  state.localDefinitions.emplace(value.local.index,
                                                 value.local);
                },
                [](const StructuredMirLocalAssignment &) {},
                [](const StructuredMirLocalCompoundAssignment &) {},
                [](const StructuredMirEvaluate &) {}},
            instruction);
      }
    }

    std::uint32_t nextLocal =
        1U + static_cast<std::uint32_t>(state.source->parameters.size());
    for (const auto temporary : temporaryDefinitions)
      state.temporaries.emplace(temporary, MirLocalId{nextLocal++});
    for (const auto &[index, local] : state.localDefinitions)
      state.locals.emplace(index, MirLocalId{nextLocal++});
  }

  MirPlace place(MirLocalId local, AccessMode access) const {
    return {options_.span, local, {}, access};
  }

  std::optional<MirOperand> lowerOperand(const StructuredMirOperand &operand,
                                         FunctionState &state,
                                         std::string_view block) {
    return std::visit(
        Overloaded{
            [&](const StructuredMirI32Constant &value)
                -> std::optional<MirOperand> {
              return MirConstantOperand{HirLiteral{
                  options_.span, i32Type,
                  HirConstValue{static_cast<std::int64_t>(value.value)}}};
            },
            [&](const StructuredMirParameter &value)
                -> std::optional<MirOperand> {
              const auto found = state.parameters.find(value.name);
              if (found == state.parameters.end()) {
                diagnose(StructuredSemanticAdapterDiagnosticCode::
                             InvalidOperand,
                         state.source->name, std::string(block),
                         "unknown parameter operand '" + value.name + "'");
                return std::nullopt;
              }
              return MirCopyOperand{place(found->second, AccessMode::Read)};
            },
            [&](const StructuredMirTemporary &value)
                -> std::optional<MirOperand> {
              const auto found = state.temporaries.find(value.index);
              if (found == state.temporaries.end()) {
                diagnose(StructuredSemanticAdapterDiagnosticCode::
                             InvalidOperand,
                         state.source->name, std::string(block),
                         "unknown temporary operand %t" +
                             std::to_string(value.index));
                return std::nullopt;
              }
              return MirCopyOperand{place(found->second, AccessMode::Read)};
            },
            [&](const StructuredMirLocal &value)
                -> std::optional<MirOperand> {
              const auto found = state.locals.find(value.index);
              const auto definition = state.localDefinitions.find(value.index);
              if (found == state.locals.end() ||
                  definition == state.localDefinitions.end()) {
                diagnose(StructuredSemanticAdapterDiagnosticCode::
                             InvalidOperand,
                         state.source->name, std::string(block),
                         "unknown local operand #" +
                             std::to_string(value.index));
                return std::nullopt;
              }
              if (definition->second != value) {
                diagnose(StructuredSemanticAdapterDiagnosticCode::
                             InvalidOperand,
                         state.source->name, std::string(block),
                         "local operand metadata disagrees with its binding");
                return std::nullopt;
              }
              return MirCopyOperand{place(found->second, AccessMode::Read)};
            }},
        operand);
  }

  static HirBinaryOperator
  lowerBinaryOperator(StructuredMirBinaryOperator operation) {
    switch (operation) {
    case StructuredMirBinaryOperator::Add:
      return HirBinaryOperator::Add;
    case StructuredMirBinaryOperator::Subtract:
      return HirBinaryOperator::Subtract;
    case StructuredMirBinaryOperator::Multiply:
      return HirBinaryOperator::Multiply;
    case StructuredMirBinaryOperator::SignedDivide:
      return HirBinaryOperator::Divide;
    }
    return HirBinaryOperator::Add;
  }

  std::optional<MirRvalue> lowerRvalue(const StructuredMirRvalue &rvalue,
                                      FunctionState &state,
                                      std::string_view block) {
    return std::visit(
        Overloaded{
            [&](const StructuredMirUse &value) -> std::optional<MirRvalue> {
              auto operand = lowerOperand(value.operand, state, block);
              if (!operand)
                return std::nullopt;
              return MirUseRvalue{std::move(*operand)};
            },
            [&](const StructuredMirBinary &value)
                -> std::optional<MirRvalue> {
              auto left = lowerOperand(value.left, state, block);
              auto right = lowerOperand(value.right, state, block);
              if (!left || !right)
                return std::nullopt;
              return MirBinaryRvalue{lowerBinaryOperator(value.operation),
                                     std::move(*left), std::move(*right)};
            },
            [&](const StructuredMirDirectCall &)
                -> std::optional<MirRvalue> {
              diagnose(StructuredSemanticAdapterDiagnosticCode::
                           UnsupportedInstruction,
                       state.source->name, std::string(block),
                       "structured direct calls cannot be represented as a "
                       "semantic MIR rvalue; a call terminator is required");
              return std::nullopt;
            }},
        rvalue);
  }

  void appendAssignment(MirBasicBlock &block, MirLocalId destination,
                        MirRvalue value) {
    block.statements.push_back(
        {options_.span,
         MirAssignStatement{place(destination, AccessMode::Write),
                            std::move(value)}});
  }

  bool requireMutableLocal(const StructuredMirLocal &local,
                           FunctionState &state, std::string_view block) {
    const auto definition = state.localDefinitions.find(local.index);
    if (definition == state.localDefinitions.end() ||
        definition->second != local) {
      diagnose(StructuredSemanticAdapterDiagnosticCode::InvalidInstruction,
               state.source->name, std::string(block),
               "assignment target local is not a matching binding");
      return false;
    }
    if (!definition->second.isMutable) {
      diagnose(StructuredSemanticAdapterDiagnosticCode::InvalidInstruction,
               state.source->name, std::string(block),
               "assignment target local is immutable");
      return false;
    }
    return true;
  }

  void lowerInstruction(const StructuredMirInstruction &instruction,
                        FunctionState &state, MirBasicBlock &block,
                        std::string_view blockName) {
    std::visit(
        Overloaded{
            [&](const StructuredMirStatement &value) {
              const auto destination =
                  state.temporaries.find(value.destination.index);
              auto rvalue = lowerRvalue(value.value, state, blockName);
              if (destination != state.temporaries.end() && rvalue)
                appendAssignment(block, destination->second,
                                 std::move(*rvalue));
            },
            [&](const StructuredMirLocalBinding &value) {
              const auto destination = state.locals.find(value.local.index);
              auto initializer =
                  lowerOperand(value.initializer, state, blockName);
              if (destination != state.locals.end() && initializer)
                appendAssignment(block, destination->second,
                                 MirUseRvalue{std::move(*initializer)});
            },
            [&](const StructuredMirLocalAssignment &value) {
              const auto destination = state.locals.find(value.local.index);
              auto operand = lowerOperand(value.value, state, blockName);
              if (requireMutableLocal(value.local, state, blockName) &&
                  destination != state.locals.end() && operand)
                appendAssignment(block, destination->second,
                                 MirUseRvalue{std::move(*operand)});
            },
            [&](const StructuredMirLocalCompoundAssignment &value) {
              const auto destination = state.locals.find(value.local.index);
              auto right = lowerOperand(value.value, state, blockName);
              if (requireMutableLocal(value.local, state, blockName) &&
                  destination != state.locals.end() && right) {
                MirOperand left = MirCopyOperand{
                    place(destination->second, AccessMode::Read)};
                appendAssignment(
                    block, destination->second,
                    MirBinaryRvalue{lowerBinaryOperator(value.operation),
                                    std::move(left), std::move(*right)});
              }
            },
            [&](const StructuredMirEvaluate &value) {
              (void)lowerOperand(value.value, state, blockName);
            }},
        instruction);
  }

  std::optional<MirEdge> edgeTo(std::string_view target, FunctionState &state,
                                std::string_view sourceBlock) {
    const auto found = state.blocks.find(std::string(target));
    if (found == state.blocks.end()) {
      diagnose(StructuredSemanticAdapterDiagnosticCode::InvalidControlFlow,
               state.source->name, std::string(sourceBlock),
               "control-flow edge targets unknown block '" +
                   std::string(target) + "'");
      return std::nullopt;
    }
    return MirEdge{found->second, MirEdgeKind::Normal};
  }

  MirTerminator lowerTerminator(const StructuredMirBasicBlock &sourceBlock,
                                FunctionState &state, MirBasicBlock &block) {
    const auto key = std::pair{state.source->name, sourceBlock.name};
    const auto override = controlFlow_.find(key);
    if (override != controlFlow_.end()) {
      usedControlFlow_.insert(key);
      return std::visit(
          Overloaded{
              [&](const StructuredSemanticGoto &value) -> MirTerminator {
                auto target = edgeTo(value.target, state, sourceBlock.name);
                if (!target)
                  return {options_.span, MirUnreachableTerminator{}};
                return {options_.span, MirGotoTerminator{*target}};
              },
              [&](const StructuredSemanticSwitch &value) -> MirTerminator {
                auto discriminant =
                    lowerOperand(value.discriminant, state, sourceBlock.name);
                auto otherwise =
                    edgeTo(value.otherwise, state, sourceBlock.name);
                std::set<std::int32_t> values;
                std::vector<MirSwitchTarget> targets;
                for (const auto &item : value.cases) {
                  if (!values.insert(item.value).second)
                    diagnose(StructuredSemanticAdapterDiagnosticCode::
                                 InvalidControlFlow,
                             state.source->name, sourceBlock.name,
                             "switch contains a duplicate case value");
                  auto target = edgeTo(item.target, state, sourceBlock.name);
                  if (target)
                    targets.push_back({HirConstValue{static_cast<std::int64_t>(
                                           item.value)},
                                       *target});
                }
                if (value.cases.empty())
                  diagnose(StructuredSemanticAdapterDiagnosticCode::
                               InvalidControlFlow,
                           state.source->name, sourceBlock.name,
                           "switch requires at least one explicit case");
                if (!discriminant || !otherwise)
                  return {options_.span, MirUnreachableTerminator{}};
                return {options_.span,
                        MirSwitchIntTerminator{std::move(*discriminant),
                                               std::move(targets),
                                               *otherwise}};
              }},
          *override->second);
    }

    const auto *sourceReturn =
        std::get_if<StructuredMirReturn>(&sourceBlock.terminator);
    if (sourceReturn == nullptr) {
      diagnose(StructuredSemanticAdapterDiagnosticCode::InvalidControlFlow,
               state.source->name, sourceBlock.name,
               "structured MIR block has no supported terminator");
      return {options_.span, MirUnreachableTerminator{}};
    }
    auto value = lowerOperand(sourceReturn->value, state, sourceBlock.name);
    if (value)
      appendAssignment(block, MirLocalId{0},
                       MirUseRvalue{std::move(*value)});
    return {options_.span, MirReturnTerminator{}};
  }

  void lowerFunction(const StructuredMirFunction &source, std::size_t index,
                     SemanticIrModule &module) {
    FunctionState state;
    state.source = &source;
    state.hirId = HirFunctionId{static_cast<std::uint32_t>(index)};
    state.target.hirFunction = state.hirId;
    state.target.span = options_.span;
    state.target.name = source.name;

    if (source.returnType != StructuredMirType::I32)
      diagnose(StructuredSemanticAdapterDiagnosticCode::InvalidFunction,
               source.name, {}, "only I32 structured MIR is supported");
    if (source.blocks.empty()) {
      diagnose(StructuredSemanticAdapterDiagnosticCode::InvalidFunction,
               source.name, {}, "structured MIR function has no basic blocks");
      return;
    }

    std::set<std::string> parameterNames;
    for (std::size_t parameterIndex = 0;
         parameterIndex < source.parameters.size(); ++parameterIndex) {
      const auto &parameter = source.parameters[parameterIndex];
      if (parameter.name.empty() ||
          !parameterNames.insert(parameter.name).second) {
        diagnose(StructuredSemanticAdapterDiagnosticCode::InvalidFunction,
                 source.name, {},
                 "function parameter name is empty or duplicate");
        continue;
      }
      state.parameters.emplace(
          parameter.name,
          MirLocalId{1U + static_cast<std::uint32_t>(parameterIndex)});
    }

    for (std::size_t blockIndex = 0; blockIndex < source.blocks.size();
         ++blockIndex) {
      const auto &sourceBlock = source.blocks[blockIndex];
      if (sourceBlock.name.empty() ||
          !state.blocks
               .emplace(sourceBlock.name,
                        MirBasicBlockId{static_cast<std::uint32_t>(blockIndex)})
               .second)
        diagnose(StructuredSemanticAdapterDiagnosticCode::InvalidBasicBlock,
                 source.name, sourceBlock.name,
                 "basic block name is empty or duplicate");
    }
    collectDefinitions(state);

    state.target.locals.push_back(
        {MirLocalId{0}, options_.span, "return", i32Type,
         MirLocalKind::Return, OwnershipKind::Copy, true, std::nullopt});
    for (std::size_t parameterIndex = 0;
         parameterIndex < source.parameters.size(); ++parameterIndex) {
      state.target.locals.push_back(
          {MirLocalId{1U + static_cast<std::uint32_t>(parameterIndex)},
           options_.span, source.parameters[parameterIndex].name, i32Type,
           MirLocalKind::Parameter, OwnershipKind::Copy, false, std::nullopt});
    }
    for (const auto &[sourceIndex, targetId] : state.temporaries) {
      state.target.locals.push_back(
          {targetId, options_.span, "t" + std::to_string(sourceIndex), i32Type,
           MirLocalKind::Temporary, OwnershipKind::Copy, true, std::nullopt});
    }
    for (const auto &[sourceIndex, targetId] : state.locals) {
      const auto &local = state.localDefinitions.at(sourceIndex);
      state.target.locals.push_back(
          {targetId, options_.span, local.name, i32Type, MirLocalKind::User,
           OwnershipKind::Copy, local.isMutable, std::nullopt});
    }

    const HirBodyId bodyId{
        static_cast<std::uint32_t>(module.hir.bodies.size())};
    module.hir.bodies.push_back({bodyId, options_.span, {}, std::nullopt});
    HirFunction hirFunction{state.hirId,
                            options_.span,
                            source.name,
                            {},
                            {},
                            i32Type,
                            bodyId,
                            std::find(options_.cAbiFunctions.begin(),
                                      options_.cAbiFunctions.end(),
                                      source.name) !=
                                    options_.cAbiFunctions.end()
                                ? HirAbi::C
                                : HirAbi::Zeno,
                            false,
                            false};
    for (std::size_t parameterIndex = 0;
         parameterIndex < source.parameters.size(); ++parameterIndex) {
      const HirPatternId patternId{
          static_cast<std::uint32_t>(module.hir.patterns.size())};
      module.hir.patterns.push_back(
          {patternId, options_.span, i32Type,
           HirBindingPattern{source.parameters[parameterIndex].name,
                             HirBindingMode::Value, std::nullopt}});
      hirFunction.parameters.push_back(
          {options_.span, static_cast<std::uint32_t>(parameterIndex), patternId,
           i32Type, AccessMode::Read});
    }
    module.hir.functions.push_back(std::move(hirFunction));

    state.target.entry = MirBasicBlockId{0};
    for (std::size_t blockIndex = 0; blockIndex < source.blocks.size();
         ++blockIndex) {
      const auto &sourceBlock = source.blocks[blockIndex];
      MirBasicBlock block;
      block.id = MirBasicBlockId{static_cast<std::uint32_t>(blockIndex)};
      block.span = options_.span;
      for (const auto &instruction : instructionStream(sourceBlock))
        lowerInstruction(instruction, state, block, sourceBlock.name);
      block.terminator = lowerTerminator(sourceBlock, state, block);
      state.target.blocks.push_back(std::move(block));
    }
    module.mir.functions.push_back(std::move(state.target));
  }

  void validateUnusedControlFlow() {
    for (const auto &[key, flow] : controlFlow_) {
      (void)flow;
      if (!usedControlFlow_.contains(key))
        diagnose(StructuredSemanticAdapterDiagnosticCode::InvalidControlFlow,
                 key.first, key.second,
                 "control-flow override names an unknown function or block");
    }
  }
};

} // namespace

StructuredSemanticAdapterResult adaptStructuredMirToSemantic(
    const StructuredMirModule &module,
    const StructuredSemanticAdapterOptions &options) {
  return Adapter(module, options).run();
}

StructuredVerifiedLlvmResult lowerStructuredMirToVerifiedLlvm(
    const StructuredMirModule &module,
    const StructuredSemanticAdapterOptions &options) {
  StructuredSemanticAdapterResult adapted =
      adaptStructuredMirToSemantic(module, options);
  if (!adapted.accepted())
    return {std::nullopt, {}, std::move(adapted.diagnostics), {}};

  LlvmLoweringResult lowered = lowerSemanticMirToLlvmIr(*adapted.module);
  if (!lowered.accepted())
    return {std::move(adapted.module), {}, {},
            std::move(lowered.diagnostics)};
  return {std::move(adapted.module), std::move(lowered.ir), {}, {}};
}

} // namespace zeno::stage0::semantic
