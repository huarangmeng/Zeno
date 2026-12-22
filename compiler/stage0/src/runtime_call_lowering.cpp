#include "runtime_call_lowering.h"

#include <algorithm>
#include <map>
#include <set>
#include <tuple>
#include <utility>

namespace zeno::stage0::semantic {
namespace {

using runtime::RuntimeAbiType;
using runtime::RuntimeCType;
using runtime::RuntimeFunctionAbi;
using runtime::RuntimeNeed;
using runtime::RuntimeSemanticId;
using runtime::RuntimeSemanticOperation;
using runtime::RuntimeSemanticOwner;
using runtime::RuntimeSymbolContract;

struct CallShape {
  std::vector<HirTypeId> parameters;
  HirTypeId result;

  auto operator<=>(const CallShape &) const = default;
};

class Lowerer {
public:
  Lowerer(const SemanticIrModule &input,
          const std::vector<RuntimeCallSite> &sites,
          const runtime::RuntimeSymbolRegistry &registry,
          RuntimeCallLoweringOptions options)
      : module_(input), sites_(sites), registry_(registry), options_(options) {}

  RuntimeCallLoweringResult run() {
    if (!registry_.accepted()) {
      for (const auto &issue : registry_.diagnostics())
        diagnose(RuntimeCallLoweringDiagnosticCode::RegistryRejected,
                 module_.hir.span, issue.subject, issue.message);
      return finish();
    }
    if (options_.pointerBitWidth != 32 && options_.pointerBitWidth != 64) {
      diagnose(RuntimeCallLoweringDiagnosticCode::AbiMismatch,
               module_.hir.span, "pointer-width",
               "runtime call lowering requires a 32-bit or 64-bit pointer ABI");
      return finish();
    }

    std::set<std::pair<std::uint32_t, std::uint32_t>> seen;
    for (const auto &site : sites_) {
      const auto key = std::pair{site.caller.value, site.block.value};
      if (!seen.insert(key).second) {
        diagnose(RuntimeCallLoweringDiagnosticCode::DuplicateCallSite,
                 module_.hir.span, runtime::semanticIdSpelling(site.semanticId),
                 "multiple runtime semantic markers target the same MIR call");
        continue;
      }
      lower(site);
    }

    if (!diagnostics_.empty())
      return finish();

    const auto verification = verifySemanticIr(module_);
    for (const auto &issue : verification.issues)
      diagnose(RuntimeCallLoweringDiagnosticCode::SemanticIrRejected,
               issue.span, "semantic-ir", issue.message);
    return finish();
  }

private:
  SemanticIrModule module_;
  const std::vector<RuntimeCallSite> &sites_;
  const runtime::RuntimeSymbolRegistry &registry_;
  RuntimeCallLoweringOptions options_;
  std::vector<LoweredRuntimeCall> calls_;
  std::set<RuntimeNeed> needs_;
  std::vector<RuntimeCallLoweringDiagnostic> diagnostics_;
  std::map<RuntimeSemanticId, std::pair<HirFunctionId, CallShape>> externs_;

  void diagnose(RuntimeCallLoweringDiagnosticCode code, SourceSpan span,
                std::string subject, std::string message) {
    diagnostics_.push_back(
        {code, std::move(span), std::move(subject), std::move(message)});
  }

  RuntimeCallLoweringResult finish() {
    std::sort(diagnostics_.begin(), diagnostics_.end(),
              [](const auto &left, const auto &right) {
                return std::tie(left.span.file, left.span.begin.offset,
                                left.subject, left.code, left.message) <
                       std::tie(right.span.file, right.span.begin.offset,
                                right.subject, right.code, right.message);
              });
    std::sort(calls_.begin(), calls_.end(), [](const auto &left,
                                              const auto &right) {
      return std::tie(left.caller.value, left.block.value, left.semanticId) <
             std::tie(right.caller.value, right.block.value, right.semanticId);
    });
    RuntimeCallLoweringResult result;
    if (diagnostics_.empty())
      result.module = std::move(module_);
    result.calls = std::move(calls_);
    result.runtimeNeeds.assign(needs_.begin(), needs_.end());
    result.diagnostics = std::move(diagnostics_);
    return result;
  }

  static MirFunction *findMirFunction(SemanticIrModule &module,
                                      HirFunctionId id) {
    const auto found = std::find_if(
        module.mir.functions.begin(), module.mir.functions.end(),
        [&](const auto &function) { return function.hirFunction == id; });
    return found == module.mir.functions.end() ? nullptr : &*found;
  }

  static MirBasicBlock *findBlock(MirFunction &function,
                                  MirBasicBlockId id) {
    const auto found = std::find_if(
        function.blocks.begin(), function.blocks.end(),
        [&](const auto &block) { return block.id == id; });
    return found == function.blocks.end() ? nullptr : &*found;
  }

  const HirType *type(HirTypeId id) const { return module_.hir.find(id); }

  HirTypeId resolveAlias(HirTypeId id) const {
    std::set<std::uint32_t> seen;
    while (id.valid() && seen.insert(id.value).second) {
      const auto *node = type(id);
      if (node == nullptr)
        break;
      const auto *named = std::get_if<HirNamedType>(&node->payload);
      if (named == nullptr)
        break;
      const auto *declaration = module_.hir.find(named->declaration);
      if (declaration == nullptr)
        break;
      const auto *alias =
          std::get_if<HirTypeAliasDeclaration>(&declaration->payload);
      if (alias == nullptr)
        break;
      id = alias->target;
    }
    return id;
  }

  bool sameLoweringType(HirTypeId left, HirTypeId right) const {
    if (left == right)
      return true;
    left = resolveAlias(left);
    right = resolveAlias(right);
    if (left == right)
      return true;
    const auto *leftNode = type(left);
    const auto *rightNode = type(right);
    if (leftNode == nullptr || rightNode == nullptr)
      return false;
    if (std::holds_alternative<HirReferenceType>(leftNode->payload) &&
        std::holds_alternative<HirReferenceType>(rightNode->payload))
      return true;
    if (std::holds_alternative<HirFunctionType>(leftNode->payload) &&
        std::holds_alternative<HirFunctionType>(rightNode->payload))
      return true;
    if (matchesByteViewAbi(left) && matchesByteViewAbi(right))
      return true;
    const auto *leftPrimitive =
        std::get_if<HirPrimitiveType>(&leftNode->payload);
    const auto *rightPrimitive =
        std::get_if<HirPrimitiveType>(&rightNode->payload);
    return leftPrimitive != nullptr && rightPrimitive != nullptr &&
           leftPrimitive->kind == rightPrimitive->kind;
  }

  bool shapesCompatible(const CallShape &left, const CallShape &right) const {
    if (!sameLoweringType(left.result, right.result) ||
        left.parameters.size() != right.parameters.size())
      return false;
    for (std::size_t index = 0; index < left.parameters.size(); ++index) {
      if (!sameLoweringType(left.parameters[index], right.parameters[index]))
        return false;
    }
    return true;
  }

  HirTypeId projectedType(const MirFunction &function,
                          const MirPlace &place) const {
    const auto local = std::find_if(
        function.locals.begin(), function.locals.end(),
        [&](const auto &item) { return item.id == place.local; });
    if (local == function.locals.end())
      return {};
    HirTypeId current = local->type;
    for (const auto &projection : place.projections) {
      if (std::holds_alternative<MirDerefProjection>(projection)) {
        const auto *node = type(current);
        const auto *reference =
            node == nullptr ? nullptr
                            : std::get_if<HirReferenceType>(&node->payload);
        if (reference == nullptr)
          return {};
        current = reference->referent;
      } else if (const auto *field =
                     std::get_if<MirFieldProjection>(&projection)) {
        current = field->type;
      } else {
        return {};
      }
    }
    return current;
  }

  std::optional<HirTypeId> operandType(const MirFunction &function,
                                       const MirOperand &operand,
                                       bool &functionPointer) const {
    functionPointer = false;
    return std::visit(
        [&](const auto &value) -> std::optional<HirTypeId> {
          using Value = std::decay_t<decltype(value)>;
          if constexpr (std::is_same_v<Value, MirCopyOperand> ||
                        std::is_same_v<Value, MirMoveOperand>) {
            const HirTypeId result = projectedType(function, value.place);
            return result.valid() ? std::optional{result} : std::nullopt;
          } else if constexpr (std::is_same_v<Value, MirConstantOperand>) {
            return value.literal.type.valid()
                       ? std::optional{value.literal.type}
                       : std::nullopt;
          } else {
            functionPointer = true;
            return std::nullopt;
          }
        },
        operand);
  }

  static bool isCallback(RuntimeCType type) {
    return type == RuntimeCType::ThreadEntry ||
           type == RuntimeCType::HashFunction ||
           type == RuntimeCType::KeyEqualFunction ||
           type == RuntimeCType::TaskEntry;
  }

  bool matchesByteViewAbi(HirTypeId id) const {
    id = resolveAlias(id);
    std::set<std::uint32_t> seen;
    while (id.valid() && seen.insert(id.value).second) {
      const auto *node = type(id);
      if (node == nullptr)
        return false;
      if (std::holds_alternative<HirSliceType>(node->payload))
        return true;
      if (const auto *primitive =
              std::get_if<HirPrimitiveType>(&node->payload)) {
        return primitive->kind == HirPrimitiveKind::String;
      }
      const auto *named = std::get_if<HirNamedType>(&node->payload);
      if (named == nullptr)
        return false;
      const auto *declaration = module_.hir.find(named->declaration);
      if (declaration == nullptr)
        return false;
      if (const auto *alias =
              std::get_if<HirTypeAliasDeclaration>(&declaration->payload)) {
        id = alias->target;
        continue;
      }
      const auto *structure =
          std::get_if<HirStructDeclaration>(&declaration->payload);
      if (structure == nullptr)
        return false;
      if (structure->builtinRole == HirBuiltinTypeRole::Text ||
          structure->builtinRole == HirBuiltinTypeRole::Slice ||
          structure->builtinRole == HirBuiltinTypeRole::MutSlice)
        return true;
      // Bridge and builtin declarations may retain a plain name without role
      // metadata in imported modules.
      return declaration->name == "Text" || declaration->name == "Bytes" ||
             declaration->name == "MutBytes" ||
             declaration->name == "zeno_stage0_bytes";
    }
    return false;
  }

  bool matchesAbi(HirTypeId id, const RuntimeAbiType &abi) const {
    id = resolveAlias(id);
    const auto *node = type(id);
    if (node == nullptr)
      return false;
    if (abi.pointerDepth > 0 || isCallback(abi.type))
      return std::holds_alternative<HirReferenceType>(node->payload) ||
             std::holds_alternative<HirFunctionType>(node->payload);
    if (abi.type == RuntimeCType::Bytes)
      return matchesByteViewAbi(id);
    if (abi.type == RuntimeCType::Void)
      return std::holds_alternative<HirPrimitiveType>(node->payload) &&
             std::get<HirPrimitiveType>(node->payload).kind ==
                 HirPrimitiveKind::Unit;
    if (abi.type == RuntimeCType::CChar)
      return false;
    const auto *primitive = std::get_if<HirPrimitiveType>(&node->payload);
    if (primitive == nullptr)
      return false;
    switch (abi.type) {
    case RuntimeCType::U8:
      return primitive->kind == HirPrimitiveKind::U8;
    case RuntimeCType::I32:
      return primitive->kind == HirPrimitiveKind::I32;
    case RuntimeCType::U32:
      return primitive->kind == HirPrimitiveKind::U32;
    case RuntimeCType::U64:
      return primitive->kind == HirPrimitiveKind::U64;
    case RuntimeCType::USize:
      return primitive->kind == (options_.pointerBitWidth == 64
                                     ? HirPrimitiveKind::U64
                                     : HirPrimitiveKind::U32);
    default:
      return false;
    }
  }

  HirTypeId findOrAddPrimitive(HirPrimitiveKind kind, const SourceSpan &span) {
    const auto found = std::find_if(
        module_.hir.types.begin(), module_.hir.types.end(), [&](const auto &item) {
          const auto *primitive = std::get_if<HirPrimitiveType>(&item.payload);
          return primitive != nullptr && primitive->kind == kind;
        });
    if (found != module_.hir.types.end())
      return found->id;
    const HirTypeId id{nextId(module_.hir.types)};
    module_.hir.types.push_back({id, span, HirPrimitiveType{kind}});
    return id;
  }

  HirTypeId findOrAddOpaquePointer(const SourceSpan &span) {
    const HirTypeId u8 = findOrAddPrimitive(HirPrimitiveKind::U8, span);
    const auto found = std::find_if(
        module_.hir.types.begin(), module_.hir.types.end(), [&](const auto &item) {
          const auto *reference = std::get_if<HirReferenceType>(&item.payload);
          return reference != nullptr && reference->referent == u8 &&
                 reference->access == AccessMode::BorrowShared;
        });
    if (found != module_.hir.types.end())
      return found->id;
    const HirTypeId id{nextId(module_.hir.types)};
    module_.hir.types.push_back(
        {id, span, HirReferenceType{u8, AccessMode::BorrowShared}});
    return id;
  }

  template <typename Node> static std::uint32_t nextId(const std::vector<Node> &nodes) {
    std::uint32_t result = 0;
    for (const auto &node : nodes)
      if (node.id.valid())
        result = std::max(result, node.id.value + 1);
    return result;
  }

  static std::uint32_t nextFunctionId(const HirModule &module) {
    std::uint32_t result = 0;
    for (const auto &function : module.functions)
      if (function.id.valid())
        result = std::max(result, function.id.value + 1);
    return result;
  }

  static std::uint32_t nextBlockId(const MirFunction &function) {
    std::uint32_t result = 0;
    for (const auto &block : function.blocks)
      if (block.id.valid())
        result = std::max(result, block.id.value + 1);
    return result;
  }

  static std::uint32_t nextLocalId(const MirFunction &function) {
    std::uint32_t result = 0;
    for (const auto &local : function.locals)
      if (local.id.valid())
        result = std::max(result, local.id.value + 1);
    return result;
  }

  bool validateCallShape(const RuntimeSymbolContract &contract,
                         const RuntimeCallSite &site,
                         const MirFunction &function,
                         const MirCallTerminator &call, CallShape &shape,
                         const SourceSpan &span) {
    const std::string subject = runtime::semanticIdSpelling(site.semanticId);
    if (site.abi != contract.abi) {
      diagnose(RuntimeCallLoweringDiagnosticCode::AbiMismatch, span, subject,
               "runtime call ABI marker disagrees with the registry contract");
      return false;
    }
    if (call.arguments.size() != contract.abi.parameters.size()) {
      diagnose(RuntimeCallLoweringDiagnosticCode::ArgumentCountMismatch, span,
               subject, "runtime call argument count disagrees with its ABI");
      return false;
    }
    shape.parameters.reserve(call.arguments.size());
    for (std::size_t index = 0; index < call.arguments.size(); ++index) {
      bool functionPointer = false;
      const auto actual = operandType(function, call.arguments[index],
                                      functionPointer);
      if (isCallback(contract.abi.parameters[index].type)) {
        const bool directFunction =
            std::holds_alternative<MirFunctionOperand>(call.arguments[index]);
        if (!directFunction && !actual) {
          diagnose(RuntimeCallLoweringDiagnosticCode::UnsupportedCallbackAbi,
                   span, subject,
                   "runtime callback operand has no typed function or pointer "
                   "MIR form");
          return false;
        }
        if (actual && !matchesAbi(*actual, contract.abi.parameters[index])) {
          diagnose(RuntimeCallLoweringDiagnosticCode::OperandTypeMismatch,
                   span, subject,
                   "runtime callback operand " + std::to_string(index) +
                       " disagrees with its ABI type");
          return false;
        }
        shape.parameters.push_back(actual ? *actual
                                          : findOrAddOpaquePointer(span));
        continue;
      }
      if (functionPointer || !actual ||
          !matchesAbi(*actual, contract.abi.parameters[index])) {
        diagnose(RuntimeCallLoweringDiagnosticCode::OperandTypeMismatch, span,
                 subject, "runtime call operand " + std::to_string(index) +
                              " disagrees with its ABI type");
        return false;
      }
      shape.parameters.push_back(*actual);
    }

    if (contract.abi.result.type == RuntimeCType::Void &&
        contract.abi.result.pointerDepth == 0) {
      if (call.destination) {
        diagnose(RuntimeCallLoweringDiagnosticCode::ResultTypeMismatch, span,
                 subject, "void runtime call has a destination");
        return false;
      }
      shape.result = findOrAddPrimitive(HirPrimitiveKind::Unit, span);
    } else {
      if (!call.destination) {
        diagnose(RuntimeCallLoweringDiagnosticCode::ResultTypeMismatch, span,
                 subject, "non-void runtime call has no destination");
        return false;
      }
      shape.result = projectedType(function, *call.destination);
      if (!shape.result.valid() || !matchesAbi(shape.result, contract.abi.result)) {
        diagnose(RuntimeCallLoweringDiagnosticCode::ResultTypeMismatch, span,
                 subject, "runtime call destination disagrees with its ABI type");
        return false;
      }
    }
    return true;
  }

  HirFunctionId externFunction(const RuntimeSymbolContract &contract,
                               const CallShape &shape,
                               const SourceSpan &span) {
    const auto existing = externs_.find(contract.semanticId);
    if (existing != externs_.end()) {
      if (!shapesCompatible(existing->second.second, shape)) {
        diagnose(RuntimeCallLoweringDiagnosticCode::InconsistentCallShape,
                 span, runtime::semanticIdSpelling(contract.semanticId),
                 "one runtime semantic ID was used with incompatible HIR call "
                 "shapes");
        return {};
      }
      return existing->second.first;
    }

    const HirFunctionId id{nextFunctionId(module_.hir)};
    HirFunction function;
    function.id = id;
    function.span = span;
    function.name = contract.symbol;
    function.returnType = shape.result;
    function.abi = HirAbi::C;
    function.isExtern = true;
    for (std::size_t index = 0; index < shape.parameters.size(); ++index) {
      const HirPatternId patternId{nextId(module_.hir.patterns)};
      module_.hir.patterns.push_back(
          {patternId, span, shape.parameters[index], HirWildcardPattern{}});
      function.parameters.push_back({span, static_cast<std::uint32_t>(index),
                                     patternId, shape.parameters[index],
                                     AccessMode::Read});
    }
    module_.hir.functions.push_back(std::move(function));
    externs_.emplace(contract.semanticId, std::pair{id, shape});
    return id;
  }

  void propagate(MirFunction &function, const RuntimeSymbolContract &contract) {
    function.facts.effects.add(Effect::ForeignCall);
    if (contract.effects.mayPanic)
      function.facts.effects.add(Effect::MayPanic);
    if (contract.effects.mayAllocate)
      function.facts.effects.add(Effect::Allocates);
    for (const auto need : contract.runtimeNeeds)
      needs_.insert(need);
  }

  bool shouldAddOomBranch(RuntimeSemanticId id) const {
    return options_.lowerDefaultAllocatorFailure &&
           id.owner == RuntimeSemanticOwner::Allocator &&
           (id.operation == RuntimeSemanticOperation::Allocate ||
            id.operation == RuntimeSemanticOperation::Reallocate);
  }

  void addAllocatorFailureBranch(MirFunction &function, MirBasicBlockId blockId,
                                 const RuntimeSymbolContract &allocator) {
    MirBasicBlock *block = findBlock(function, blockId);
    auto *call = block == nullptr
                     ? nullptr
                     : std::get_if<MirCallTerminator>(&block->terminator.payload);
    if (call == nullptr || !call->destination)
      return;

    const RuntimeSemanticId oomId{RuntimeSemanticOwner::Oom,
                                  options_.oomOperation};
    const auto lookup = registry_.lookup(oomId, options_.profile);
    if (!lookup.accepted() || lookup.contract == nullptr ||
        lookup.contract->abi.parameters.size() != 1 ||
        lookup.contract->abi.parameters[0].pointerDepth == 0 ||
        lookup.contract->abi.result.type != RuntimeCType::Void ||
        !lookup.contract->abi.noReturn) {
      diagnose(RuntimeCallLoweringDiagnosticCode::InvalidAllocatorFailureContract,
               block->span, runtime::semanticIdSpelling(oomId),
               "default allocator failure requires an available no-return OOM pointer ABI");
      return;
    }

    const MirEdge success = call->next;
    const MirPlace allocation = *call->destination;
    const HirTypeId pointerType = projectedType(function, allocation);
    const HirTypeId boolType = findOrAddPrimitive(HirPrimitiveKind::Bool, block->span);
    const HirTypeId oomPointerType = findOrAddOpaquePointer(block->span);
    const MirLocalId failedLocal{nextLocalId(function)};
    function.locals.push_back({failedLocal, block->span, "runtime.alloc.failed",
                               boolType, MirLocalKind::Temporary,
                               OwnershipKind::Copy, false, std::nullopt});

    const std::uint32_t firstBlock = nextBlockId(function);
    const MirBasicBlockId checkId{firstBlock};
    const MirBasicBlockId oomBlockId{firstBlock + 1};
    const MirBasicBlockId unreachableId{firstBlock + 2};
    call->next = {checkId, MirEdgeKind::Normal};

    const MirPlace failedPlace{block->span, failedLocal, {}, AccessMode::Write};
    const MirOperand allocationValue = MirCopyOperand{allocation};
    const MirOperand nullAllocation = MirConstantOperand{
        HirLiteral{block->span, pointerType, HirNullValue{}}};
    MirBasicBlock check{
        checkId,
        block->span,
        false,
        {{block->span,
          MirAssignStatement{failedPlace,
                             MirBinaryRvalue{HirBinaryOperator::Equal,
                                             allocationValue,
                                             nullAllocation}}}},
        {block->span,
         MirSwitchIntTerminator{
             MirCopyOperand{{block->span, failedLocal, {}, AccessMode::Read}},
             {{true, {oomBlockId, MirEdgeKind::Normal}}}, success}}};

    CallShape oomShape{{oomPointerType},
                       findOrAddPrimitive(HirPrimitiveKind::Unit, block->span)};
    const HirFunctionId oomFunction =
        externFunction(*lookup.contract, oomShape, block->span);
    if (!oomFunction.valid())
      return;
    MirBasicBlock oomBlock{
        oomBlockId,
        block->span,
        false,
        {},
        {block->span,
         MirCallTerminator{
             MirFunctionOperand{oomFunction, {}},
             {MirConstantOperand{
                 HirLiteral{block->span, oomPointerType, HirNullValue{}}}},
             std::nullopt,
             {unreachableId, MirEdgeKind::Normal},
             std::nullopt}}};
    MirBasicBlock unreachable{unreachableId, block->span, false, {},
                              {block->span, MirUnreachableTerminator{}}};
    function.blocks.push_back(std::move(check));
    function.blocks.push_back(std::move(oomBlock));
    function.blocks.push_back(std::move(unreachable));
    propagate(function, *lookup.contract);
    calls_.push_back({function.hirFunction, oomBlockId, oomId, oomFunction,
                      lookup.contract->symbol});
    (void)allocator;
  }

  void lower(const RuntimeCallSite &site) {
    const auto lookup = registry_.lookup(site.semanticId, options_.profile);
    if (!lookup.accepted() || lookup.contract == nullptr) {
      for (const auto &issue : lookup.diagnostics)
        diagnose(RuntimeCallLoweringDiagnosticCode::RegistryRejected,
                 module_.hir.span, issue.subject, issue.message);
      return;
    }
    MirFunction *function = findMirFunction(module_, site.caller);
    if (function == nullptr) {
      diagnose(RuntimeCallLoweringDiagnosticCode::UnknownCaller,
               module_.hir.span, runtime::semanticIdSpelling(site.semanticId),
               "runtime call marker names an unknown MIR caller");
      return;
    }
    MirBasicBlock *block = findBlock(*function, site.block);
    if (block == nullptr) {
      diagnose(RuntimeCallLoweringDiagnosticCode::UnknownBlock, function->span,
               runtime::semanticIdSpelling(site.semanticId),
               "runtime call marker names an unknown MIR block");
      return;
    }
    auto *call = std::get_if<MirCallTerminator>(&block->terminator.payload);
    if (call == nullptr) {
      diagnose(RuntimeCallLoweringDiagnosticCode::NotCallTerminator,
               block->span, runtime::semanticIdSpelling(site.semanticId),
               "runtime call marker does not target a MIR call terminator");
      return;
    }

    CallShape shape;
    if (!validateCallShape(*lookup.contract, site, *function, *call, shape,
                           block->span))
      return;
    const HirFunctionId runtimeFunction =
        externFunction(*lookup.contract, shape, block->span);
    if (!runtimeFunction.valid())
      return;
    call->callee = MirFunctionOperand{runtimeFunction, {}};
    propagate(*function, *lookup.contract);
    calls_.push_back({site.caller, site.block, site.semanticId,
                      runtimeFunction, lookup.contract->symbol});
    if (shouldAddOomBranch(site.semanticId))
      addAllocatorFailureBranch(*function, site.block, *lookup.contract);
  }
};

} // namespace

RuntimeCallLoweringResult lowerRuntimeCalls(
    const SemanticIrModule &module, const std::vector<RuntimeCallSite> &calls,
    const runtime::RuntimeSymbolRegistry &registry,
    RuntimeCallLoweringOptions options) {
  return Lowerer(module, calls, registry, options).run();
}

} // namespace zeno::stage0::semantic
