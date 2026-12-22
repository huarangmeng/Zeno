#include "package_ctfe.h"

#include <algorithm>
#include <deque>
#include <limits>
#include <map>
#include <set>
#include <string_view>
#include <tuple>
#include <utility>

namespace zeno::stage0::semantic {
namespace {

bool powerOfTwo(std::uint64_t value) {
  return value != 0 && (value & (value - 1)) == 0;
}

SourceSpan moduleSpan(const SemanticIrModule &module) {
  return module.hir.span;
}

class Materializer {
public:
  Materializer(const SemanticIrModule &module, const PackageCtfePlan &plan,
               PackageCtfeOptions options)
      : module_(module), plan_(plan), options_(options) {}

  PackageCtfeResult run() {
    if (!validateModule() || !validateTarget() || !indexFunctions() ||
        !indexPolicies() || !validateRequests()) {
      finish();
      return std::move(result_);
    }

    std::vector<const PackageCtfeValueRequest *> values;
    values.reserve(plan_.values.size());
    for (const auto &request : plan_.values)
      values.push_back(&request);
    std::ranges::sort(values, {}, &PackageCtfeValueRequest::id);
    for (const auto *request : values)
      materialize(*request);

    std::vector<const PackageCtfeLayoutRequest *> layouts;
    layouts.reserve(plan_.layouts.size());
    for (const auto &request : plan_.layouts)
      layouts.push_back(&request);
    std::ranges::sort(layouts, {}, &PackageCtfeLayoutRequest::id);
    for (const auto *request : layouts)
      materialize(*request);

    finish();
    return std::move(result_);
  }

private:
  const SemanticIrModule &module_;
  const PackageCtfePlan &plan_;
  PackageCtfeOptions options_;
  PackageCtfeResult result_;
  std::map<std::uint32_t, const HirFunction *> hirFunctions_;
  std::map<std::uint32_t, const MirFunction *> mirFunctions_;
  std::map<std::uint32_t, std::set<PackageCtfeRuntimeCapability>> policies_;
  std::map<std::uint32_t, PackageCtfeLayout> layoutCache_;
  std::set<std::uint32_t> activeLayouts_;

  void diagnose(PackageCtfeDiagnosticCode code, std::string requestId,
                const SourceSpan &span, std::string message,
                std::vector<HirFunctionId> callPath = {},
                std::optional<CtfeDiagnosticCode> interpreterCode =
                    std::nullopt) {
    result_.diagnostics.push_back(
        {code, std::move(requestId), span, std::move(message),
         std::move(callPath), interpreterCode});
  }

  bool validateModule() {
    const auto verification = verifySemanticIr(module_);
    for (const auto &issue : verification.issues) {
      diagnose(PackageCtfeDiagnosticCode::InvalidSemanticIr, {}, issue.span,
               "package CTFE requires verified semantic IR: " +
                   issue.message);
    }
    return verification.accepted();
  }

  bool validateTarget() {
    const auto &target = options_.target;
    if (target.pointerSize == 0 ||
        !powerOfTwo(target.pointerAlignment) ||
        target.enumDiscriminantSize == 0 ||
        !powerOfTwo(target.enumDiscriminantAlignment) ||
        target.stringWordCount == 0) {
      diagnose(PackageCtfeDiagnosticCode::InvalidRequest, {},
               moduleSpan(module_), "package CTFE target layout is invalid");
      return false;
    }
    return true;
  }

  bool indexFunctions() {
    for (const auto &function : module_.hir.functions)
      hirFunctions_.emplace(function.id.value, &function);
    for (const auto &function : module_.mir.functions)
      mirFunctions_.emplace(function.hirFunction.value, &function);
    return true;
  }

  bool indexPolicies() {
    bool valid = true;
    for (const auto &policy : plan_.functionPolicies) {
      if (!policy.function.valid() ||
          !hirFunctions_.contains(policy.function.value) ||
          policies_.contains(policy.function.value)) {
        diagnose(PackageCtfeDiagnosticCode::InvalidFunctionPolicy, {},
                 moduleSpan(module_),
                 "package CTFE function policy has a missing or duplicate "
                 "function");
        valid = false;
        continue;
      }
      auto &capabilities = policies_[policy.function.value];
      capabilities.insert(policy.runtimeCapabilities.begin(),
                          policy.runtimeCapabilities.end());
    }
    return valid;
  }

  bool validateRequests() {
    bool valid = true;
    std::set<std::string> ids;
    const auto validate = [&](const std::string &id, const SourceSpan &span) {
      if (id.empty()) {
        diagnose(PackageCtfeDiagnosticCode::InvalidRequest, id, span,
                 "package CTFE request id is empty");
        valid = false;
      } else if (!ids.insert(id).second) {
        diagnose(PackageCtfeDiagnosticCode::DuplicateRequest, id, span,
                 "duplicate package CTFE request id '" + id + "'");
        valid = false;
      }
    };
    for (const auto &request : plan_.values) {
      validate(request.id, request.span);
      if (request.kind == PackageCtfeValueKind::Const &&
          request.staticLifetime != PackageCtfeStaticLifetime::Trivial) {
        diagnose(PackageCtfeDiagnosticCode::InvalidRequest, request.id,
                 request.span,
                 "const CTFE request cannot carry static lifetime policy");
        valid = false;
      }
    }
    for (const auto &request : plan_.layouts)
      validate(request.id, request.span);
    return valid;
  }

  const HirFunction *hirFunction(HirFunctionId id) const {
    const auto found = hirFunctions_.find(id.value);
    return found == hirFunctions_.end() ? nullptr : found->second;
  }

  const MirFunction *mirFunction(HirFunctionId id) const {
    const auto found = mirFunctions_.find(id.value);
    return found == mirFunctions_.end() ? nullptr : found->second;
  }

  std::vector<HirFunctionId> callees(const MirFunction &function) const {
    std::set<std::uint32_t> unique;
    for (const auto &block : function.blocks) {
      const auto *call =
          std::get_if<MirCallTerminator>(&block.terminator.payload);
      if (!call)
        continue;
      if (const auto *callee =
              std::get_if<MirFunctionOperand>(&call->callee))
        unique.insert(callee->function.value);
    }
    std::vector<HirFunctionId> result;
    result.reserve(unique.size());
    for (const auto id : unique)
      result.push_back(HirFunctionId{id});
    return result;
  }

  std::optional<PackageCtfeDiagnosticCode>
  forbiddenCode(const HirFunction &hir, const MirFunction *mir) const {
    const auto policy = policies_.find(hir.id.value);
    if (policy != policies_.end()) {
      if (policy->second.contains(PackageCtfeRuntimeCapability::RuntimeIo))
        return PackageCtfeDiagnosticCode::ForbiddenRuntimeIo;
      if (policy->second.contains(PackageCtfeRuntimeCapability::Allocator))
        return PackageCtfeDiagnosticCode::ForbiddenAllocator;
      if (policy->second.contains(PackageCtfeRuntimeCapability::Thread))
        return PackageCtfeDiagnosticCode::ForbiddenThread;
      if (policy->second.contains(PackageCtfeRuntimeCapability::Task))
        return PackageCtfeDiagnosticCode::ForbiddenTask;
    }
    if (hir.isExtern || hir.abi != HirAbi::Zeno)
      return PackageCtfeDiagnosticCode::ForbiddenFfi;
    if (hir.isAsync)
      return PackageCtfeDiagnosticCode::ForbiddenTask;
    if (!mir)
      return std::nullopt;
    if (mir->facts.effects.contains(Effect::ForeignCall) ||
        mir->facts.effects.contains(Effect::UnsafeMemory) ||
        mir->facts.trust != TrustLevel::Safe)
      return PackageCtfeDiagnosticCode::ForbiddenFfi;
    if (mir->facts.effects.contains(Effect::Allocates))
      return PackageCtfeDiagnosticCode::ForbiddenAllocator;
    if (mir->facts.effects.contains(Effect::Async))
      return PackageCtfeDiagnosticCode::ForbiddenTask;
    if (mir->facts.effects.contains(Effect::MayBlock))
      return PackageCtfeDiagnosticCode::ForbiddenThread;
    return std::nullopt;
  }

  std::string_view forbiddenName(PackageCtfeDiagnosticCode code) const {
    switch (code) {
    case PackageCtfeDiagnosticCode::ForbiddenRuntimeIo:
      return "runtime I/O";
    case PackageCtfeDiagnosticCode::ForbiddenFfi:
      return "FFI, unsafe, or trusted execution";
    case PackageCtfeDiagnosticCode::ForbiddenAllocator:
      return "runtime allocation";
    case PackageCtfeDiagnosticCode::ForbiddenThread:
      return "thread or blocking runtime execution";
    case PackageCtfeDiagnosticCode::ForbiddenTask:
      return "task or async runtime execution";
    default:
      return "runtime execution";
    }
  }

  bool preflight(const PackageCtfeValueRequest &request) {
    if (request.kind == PackageCtfeValueKind::Static &&
        request.staticLifetime ==
            PackageCtfeStaticLifetime::RegistersExitDestructor) {
      diagnose(
          PackageCtfeDiagnosticCode::ForbiddenExitDestructorInitialization,
          request.id, request.span,
          "package CTFE static initializer cannot register an exit "
          "destructor");
      return false;
    }

    if (!request.function.valid() || !hirFunction(request.function)) {
      diagnose(PackageCtfeDiagnosticCode::MissingFunction, request.id,
               request.span,
               "package CTFE request names a function without verified MIR");
      return false;
    }

    struct Pending {
      HirFunctionId function;
      std::vector<HirFunctionId> path;
    };
    std::deque<Pending> pending;
    pending.push_back({request.function, {request.function}});
    std::set<std::uint32_t> visited;
    while (!pending.empty()) {
      Pending current = std::move(pending.front());
      pending.pop_front();
      if (!visited.insert(current.function.value).second)
        continue;
      const auto *hir = hirFunction(current.function);
      const auto *mir = mirFunction(current.function);
      if (!hir) {
        diagnose(PackageCtfeDiagnosticCode::MissingFunction, request.id,
                 request.span,
                 "package CTFE reachable call has no HIR declaration",
                 std::move(current.path));
        return false;
      }
      if (!hir->genericParameters.empty()) {
        diagnose(PackageCtfeDiagnosticCode::NonMonomorphizedFunction,
                 request.id, hir->span,
                 "package CTFE requires monomorphized function '" +
                     hir->name + "'",
                 std::move(current.path));
        return false;
      }
      if (const auto forbidden = forbiddenCode(*hir, mir)) {
        diagnose(*forbidden, request.id, hir->span,
                 "package CTFE cannot execute " +
                     std::string(forbiddenName(*forbidden)) +
                     " in function '" + hir->name + "'",
                 std::move(current.path));
        return false;
      }
      if (!hir->isConst) {
        diagnose(PackageCtfeDiagnosticCode::MissingConstAnnotation, request.id,
                 hir->span, "CTFE requires @Const on '" + hir->name + "'",
                 std::move(current.path));
        return false;
      }
      if (!mir) {
        diagnose(PackageCtfeDiagnosticCode::MissingFunction, request.id,
                 request.span,
                 "package CTFE reachable call has no verified MIR body",
                 std::move(current.path));
        return false;
      }
      for (const auto &block : mir->blocks) {
        const auto *call =
            std::get_if<MirCallTerminator>(&block.terminator.payload);
        if (!call)
          continue;
        if (const auto *callee =
                std::get_if<MirFunctionOperand>(&call->callee)) {
          if (!callee->genericArguments.empty()) {
            diagnose(PackageCtfeDiagnosticCode::NonMonomorphizedFunction,
                     request.id, block.terminator.span,
                     "package CTFE call retains generic arguments after "
                     "monomorphization",
                     current.path);
            return false;
          }
        }
      }
      for (const auto callee : callees(*mir)) {
        auto path = current.path;
        path.push_back(callee);
        pending.push_back({callee, std::move(path)});
      }
    }
    return true;
  }

  void materialize(const PackageCtfeValueRequest &request) {
    if (!preflight(request))
      return;
    const auto evaluated =
        CtfeInterpreter(module_, options_.interpreter)
            .evaluate(request.function, request.arguments);
    if (!evaluated.accepted()) {
      if (evaluated.diagnostics.empty()) {
        diagnose(PackageCtfeDiagnosticCode::EvaluationFailed, request.id,
                 request.span,
                 "package CTFE evaluation failed without a diagnostic");
        return;
      }
      for (const auto &diagnostic : evaluated.diagnostics) {
        std::vector<HirFunctionId> path;
        path.reserve(diagnostic.callStack.size());
        for (const auto &frame : diagnostic.callStack)
          path.push_back(frame.function);
        diagnose(PackageCtfeDiagnosticCode::EvaluationFailed, request.id,
                 diagnostic.span, diagnostic.message, std::move(path),
                 diagnostic.code);
      }
      return;
    }
    result_.materialized.push_back({request.id, *evaluated.value});
  }

  std::optional<std::uint64_t> checkedAdd(std::uint64_t left,
                                          std::uint64_t right) const {
    if (right > std::numeric_limits<std::uint64_t>::max() - left)
      return std::nullopt;
    return left + right;
  }

  std::optional<std::uint64_t> checkedMultiply(std::uint64_t left,
                                               std::uint64_t right) const {
    if (left != 0 &&
        right > std::numeric_limits<std::uint64_t>::max() / left)
      return std::nullopt;
    return left * right;
  }

  std::optional<std::uint64_t> alignUp(std::uint64_t value,
                                       std::uint64_t alignment) const {
    const auto remainder = value % alignment;
    return remainder == 0 ? std::optional(value)
                          : checkedAdd(value, alignment - remainder);
  }

  std::optional<PackageCtfeLayout>
  aggregateLayout(const std::vector<HirTypeId> &fields,
                  std::string_view requestId, const SourceSpan &span) {
    PackageCtfeLayout result;
    result.fieldOffsets.reserve(fields.size());
    for (const auto field : fields) {
      const auto layout = layoutOf(field, requestId, span);
      if (!layout)
        return std::nullopt;
      const auto offset = alignUp(result.size, layout->alignment);
      if (!offset) {
        layoutOverflow(requestId, span);
        return std::nullopt;
      }
      result.fieldOffsets.push_back(*offset);
      const auto size = checkedAdd(*offset, layout->size);
      if (!size) {
        layoutOverflow(requestId, span);
        return std::nullopt;
      }
      result.size = *size;
      result.alignment = std::max(result.alignment, layout->alignment);
    }
    const auto size = alignUp(result.size, result.alignment);
    if (!size) {
      layoutOverflow(requestId, span);
      return std::nullopt;
    }
    result.size = *size;
    return result;
  }

  std::optional<PackageCtfeLayout>
  primitiveLayout(HirPrimitiveKind kind, std::string_view requestId,
                  const SourceSpan &span) {
    switch (kind) {
    case HirPrimitiveKind::Unit:
    case HirPrimitiveKind::Never:
      return PackageCtfeLayout{0, 1, {}};
    case HirPrimitiveKind::Bool:
    case HirPrimitiveKind::I8:
    case HirPrimitiveKind::U8:
      return PackageCtfeLayout{1, 1, {}};
    case HirPrimitiveKind::I16:
    case HirPrimitiveKind::U16:
      return PackageCtfeLayout{2, 2, {}};
    case HirPrimitiveKind::Char:
    case HirPrimitiveKind::I32:
    case HirPrimitiveKind::U32:
    case HirPrimitiveKind::F32:
      return PackageCtfeLayout{4, 4, {}};
    case HirPrimitiveKind::I64:
    case HirPrimitiveKind::U64:
    case HirPrimitiveKind::F64:
      return PackageCtfeLayout{8, 8, {}};
    case HirPrimitiveKind::I128:
    case HirPrimitiveKind::U128:
      return PackageCtfeLayout{16, 16, {}};
    case HirPrimitiveKind::String: {
      const auto size = checkedMultiply(options_.target.pointerSize,
                                        options_.target.stringWordCount);
      if (!size) {
        layoutOverflow(requestId, span);
        return std::nullopt;
      }
      return PackageCtfeLayout{*size, options_.target.pointerAlignment, {}};
    }
    }
    return std::nullopt;
  }

  std::optional<PackageCtfeLayout>
  namedLayout(const HirNamedType &named, std::string_view requestId,
              const SourceSpan &span) {
    if (!named.arguments.empty()) {
      diagnose(PackageCtfeDiagnosticCode::UnsupportedLayout,
               std::string(requestId), span,
               "package CTFE layout requires a monomorphized named type");
      return std::nullopt;
    }
    const auto *declaration = module_.hir.find(named.declaration);
    if (!declaration) {
      diagnose(PackageCtfeDiagnosticCode::MissingType,
               std::string(requestId), span,
               "package CTFE named type declaration is missing");
      return std::nullopt;
    }
    if (const auto *structure =
            std::get_if<HirStructDeclaration>(&declaration->payload)) {
      if (!structure->genericParameters.empty()) {
        diagnose(PackageCtfeDiagnosticCode::UnsupportedLayout,
                 std::string(requestId), span,
                 "package CTFE struct layout is not monomorphized");
        return std::nullopt;
      }
      std::vector<HirTypeId> fields;
      fields.reserve(structure->fields.size());
      auto ordered = structure->fields;
      std::ranges::sort(ordered, {}, &HirFieldDeclaration::index);
      for (const auto &field : ordered)
        fields.push_back(field.type);
      return aggregateLayout(fields, requestId, span);
    }
    if (const auto *enumeration =
            std::get_if<HirEnumDeclaration>(&declaration->payload)) {
      if (!enumeration->genericParameters.empty()) {
        diagnose(PackageCtfeDiagnosticCode::UnsupportedLayout,
                 std::string(requestId), span,
                 "package CTFE enum layout is not monomorphized");
        return std::nullopt;
      }
      std::uint64_t payloadSize = 0;
      std::uint64_t payloadAlignment = 1;
      for (const auto &variant : enumeration->variants) {
        std::vector<HirTypeId> fields;
        fields.reserve(variant.fields.size());
        auto ordered = variant.fields;
        std::ranges::sort(ordered, {}, &HirFieldDeclaration::index);
        for (const auto &field : ordered)
          fields.push_back(field.type);
        const auto layout = aggregateLayout(fields, requestId, span);
        if (!layout)
          return std::nullopt;
        payloadSize = std::max(payloadSize, layout->size);
        payloadAlignment = std::max(payloadAlignment, layout->alignment);
      }
      const auto payloadOffset =
          alignUp(options_.target.enumDiscriminantSize, payloadAlignment);
      const auto rawSize = payloadOffset
                               ? checkedAdd(*payloadOffset, payloadSize)
                               : std::nullopt;
      const auto alignment = std::max(
          options_.target.enumDiscriminantAlignment, payloadAlignment);
      const auto size = rawSize ? alignUp(*rawSize, alignment) : std::nullopt;
      if (!size) {
        layoutOverflow(requestId, span);
        return std::nullopt;
      }
      return PackageCtfeLayout{*size, alignment, {}};
    }
    if (const auto *alias =
            std::get_if<HirTypeAliasDeclaration>(&declaration->payload)) {
      if (!alias->genericParameters.empty()) {
        diagnose(PackageCtfeDiagnosticCode::UnsupportedLayout,
                 std::string(requestId), span,
                 "package CTFE alias layout is not monomorphized");
        return std::nullopt;
      }
      return layoutOf(alias->target, requestId, span);
    }
    diagnose(PackageCtfeDiagnosticCode::UnsupportedLayout,
             std::string(requestId), span,
             "package CTFE named type has no materializable layout");
    return std::nullopt;
  }

  std::optional<PackageCtfeLayout>
  layoutOf(HirTypeId id, std::string_view requestId, const SourceSpan &span) {
    if (const auto cached = layoutCache_.find(id.value);
        cached != layoutCache_.end())
      return cached->second;
    if (!activeLayouts_.insert(id.value).second) {
      diagnose(PackageCtfeDiagnosticCode::RecursiveLayout,
               std::string(requestId), span,
               "package CTFE detected an infinitely recursive type layout");
      return std::nullopt;
    }
    struct Guard {
      std::set<std::uint32_t> &active;
      std::uint32_t id;
      ~Guard() { active.erase(id); }
    } guard{activeLayouts_, id.value};

    const auto *type = module_.hir.find(id);
    if (!type) {
      diagnose(PackageCtfeDiagnosticCode::MissingType,
               std::string(requestId), span,
               "package CTFE layout request names a missing HIR type");
      return std::nullopt;
    }

    std::optional<PackageCtfeLayout> result;
    if (const auto *primitive = std::get_if<HirPrimitiveType>(&type->payload))
      result = primitiveLayout(primitive->kind, requestId, span);
    else if (const auto *named = std::get_if<HirNamedType>(&type->payload))
      result = namedLayout(*named, requestId, span);
    else if (const auto *tuple = std::get_if<HirTupleType>(&type->payload))
      result = aggregateLayout(tuple->elements, requestId, span);
    else if (const auto *array = std::get_if<HirArrayType>(&type->payload)) {
      const auto element = layoutOf(array->element, requestId, span);
      if (element) {
        const auto stride = alignUp(element->size, element->alignment);
        const auto size = stride ? checkedMultiply(*stride, array->length)
                                 : std::nullopt;
        if (!size)
          layoutOverflow(requestId, span);
        else
          result = PackageCtfeLayout{*size, element->alignment, {}};
      }
    } else if (std::holds_alternative<HirReferenceType>(type->payload) ||
               std::holds_alternative<HirFunctionType>(type->payload)) {
      result = PackageCtfeLayout{options_.target.pointerSize,
                                 options_.target.pointerAlignment, {}};
    } else if (std::holds_alternative<HirSliceType>(type->payload)) {
      diagnose(PackageCtfeDiagnosticCode::UnsupportedLayout,
               std::string(requestId), span,
               "package CTFE cannot materialize an unsized slice layout");
    } else {
      diagnose(PackageCtfeDiagnosticCode::UnsupportedLayout,
               std::string(requestId), span,
               "package CTFE cannot materialize an inferred type layout");
    }
    if (result)
      layoutCache_[id.value] = *result;
    return result;
  }

  void layoutOverflow(std::string_view requestId, const SourceSpan &span) {
    diagnose(PackageCtfeDiagnosticCode::LayoutOverflow,
             std::string(requestId), span,
             "package CTFE type layout exceeds the target size range");
  }

  void materialize(const PackageCtfeLayoutRequest &request) {
    const auto layout = layoutOf(request.type, request.id, request.span);
    if (layout)
      result_.materialized.push_back({request.id, *layout});
  }

  void finish() {
    std::ranges::sort(
        result_.materialized, {}, &PackageCtfeMaterialized::id);
    std::ranges::sort(result_.diagnostics, [](const auto &left,
                                             const auto &right) {
      return std::tie(left.requestId, left.code, left.span.file,
                      left.span.begin.offset, left.message, left.callPath,
                      left.interpreterCode) <
             std::tie(right.requestId, right.code, right.span.file,
                      right.span.begin.offset, right.message, right.callPath,
                      right.interpreterCode);
    });
    if (!result_.diagnostics.empty())
      result_.materialized.clear();
  }
};

} // namespace

PackageCtfeResult materializePackageCtfe(const SemanticIrModule &module,
                                         const PackageCtfePlan &plan,
                                         PackageCtfeOptions options) {
  return Materializer(module, plan, options).run();
}

} // namespace zeno::stage0::semantic
