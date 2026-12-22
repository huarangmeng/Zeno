#include "llvm_lowering.h"
#include "hir_semantics.h"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cstdint>
#include <iomanip>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string_view>
#include <type_traits>
#include <utility>

namespace zeno::stage0::semantic {
namespace {

template <typename... Ts> struct Overloaded : Ts... {
  using Ts::operator()...;
};
template <typename... Ts> Overloaded(Ts...) -> Overloaded<Ts...>;

struct Value {
  HirTypeId type;
  std::string llvmType;
  std::string expression;
};

struct PlaceValue {
  HirTypeId type;
  std::string llvmType;
  std::string pointer;
  std::optional<HirDeclarationId> enumDeclaration;
  std::optional<std::uint32_t> enumVariantIndex;
};

bool isIdentifierStart(unsigned char value) {
  return std::isalpha(value) != 0 || value == '-' || value == '$' ||
         value == '.' || value == '_';
}

bool isIdentifierContinue(unsigned char value) {
  return isIdentifierStart(value) || std::isdigit(value) != 0;
}

std::string llvmName(std::string_view name) {
  if (!name.empty() && isIdentifierStart(static_cast<unsigned char>(name[0])) &&
      std::all_of(name.begin() + 1, name.end(), [](unsigned char value) {
        return isIdentifierContinue(value);
      }))
    return "@" + std::string(name);

  std::ostringstream out;
  out << "@\"";
  for (const unsigned char value : name) {
    if (value == '\\' || value == '"') {
      out << '\\' << std::uppercase << std::hex << std::setw(2)
          << std::setfill('0') << static_cast<unsigned>(value)
          << std::nouppercase << std::dec << std::setfill(' ');
    } else if (value < 0x20U || value >= 0x7fU) {
      out << '\\' << std::uppercase << std::hex << std::setw(2)
          << std::setfill('0') << static_cast<unsigned>(value)
          << std::nouppercase << std::dec << std::setfill(' ');
    } else {
      out << static_cast<char>(value);
    }
  }
  out << '"';
  return out.str();
}

std::string blockName(MirBasicBlockId id) {
  return "bb" + std::to_string(id.value);
}

std::string leafName(std::string_view name) {
  const std::size_t separator = name.rfind("::");
  std::string result(
      separator == std::string_view::npos ? name : name.substr(separator + 2));
  if (const std::size_t mono = result.find("$mono$");
      mono != std::string::npos)
    result.resize(mono);
  return result;
}

// Builtin declarations are deduplicated by source lowering with `#2`-style
// suffixes and monomorphization uses `$mono$<hash>`.  Builtin shims match on
// the canonical symbol name so overloads and specializations share one shim.
std::string normalizedBuiltinName(std::string_view raw) {
  std::string result = leafName(raw);
  if (const std::size_t hash = result.rfind('#');
      hash != std::string::npos && hash + 1 < result.size() &&
      std::all_of(result.begin() + hash + 1, result.end(),
                  [](unsigned char value) { return std::isdigit(value) != 0; })) {
    result.resize(hash);
  }
  return result;
}

constexpr std::string_view kStringBufferLlvm =
    "{ ptr, i64, i64, i64, { ptr, ptr, ptr } }";
constexpr std::string_view kVectorLlvm =
    "{ ptr, i64, i64, i64, i64, i64, { ptr, ptr, ptr } }";
constexpr std::string_view kHashMapLlvm =
    "{ ptr, ptr, ptr, ptr, ptr, i64, i64, i64, i64, i64, i64, i64, i64, i64, "
    "ptr, ptr, ptr, { ptr, ptr, ptr } }";
constexpr std::string_view kHostBufferLlvm = "{ ptr, i64, i64 }";
constexpr std::string_view kCommandStateLlvm =
    "{ { ptr, i64 }, { ptr, i64, i64, i64, i64, i64, { ptr, ptr, ptr } } }";
constexpr std::string_view kCommandLlvm = "{ ptr }";

std::string methodLeaf(std::string_view name) {
  const std::size_t dot = name.rfind('.');
  return std::string(dot == std::string_view::npos ? name
                                                   : name.substr(dot + 1));
}

bool endsWithWord(std::string_view name, std::string_view suffix) {
  return name.ends_with(suffix);
}

class ModuleLowerer {
public:
  explicit ModuleLowerer(const SemanticIrModule &module,
                         LlvmLoweringOptions options = {})
      : module_(module), options_(options) {}

  LlvmLoweringResult lower() {
    for (const auto &function : module_.hir.functions) {
      if (!function.isExtern && function.abi == HirAbi::Zeno &&
          !function.exportedSymbol && leafName(function.name) == "main") {
        zenoEntry_ = &function;
        break;
      }
    }
    collectInterfaceInfo();
    emitTypeDefinitions();
    emitVtables();
    emitExternalDeclarations();
    for (const auto &function : module_.mir.functions)
      lowerFunction(function);
    emitNativeMainWrapper();

    LlvmLoweringResult result;
    result.diagnostics = std::move(diagnostics_);
    if (result.diagnostics.empty()) {
      std::ostringstream complete;
      complete << "; Zeno verified semantic MIR, LLVM 22 compatible\n"
               << "source_filename = \"zeno-semantic-mir\"\n\n";
      if (!typeDefinitions_.str().empty())
        complete << typeDefinitions_.str() << '\n';
      if (!globals_.str().empty())
        complete << globals_.str() << '\n';
      if (!declarations_.str().empty())
        complete << declarations_.str() << '\n';
      complete << functions_.str();
      result.ir = std::move(complete).str();
    }
    return result;
  }

private:
  const SemanticIrModule &module_;
  LlvmLoweringOptions options_;
  std::vector<LlvmLoweringDiagnostic> diagnostics_;
  std::ostringstream typeDefinitions_;
  std::ostringstream globals_;
  std::ostringstream declarations_;
  std::ostringstream functions_;
  std::map<std::string, std::string> stringGlobals_;
  std::set<std::string> declaredSymbols_;
  struct PendingFailure {
    std::string label;
    std::string message;
    SourceSpan span;
  };
  std::vector<PendingFailure> pendingFailures_;
  std::set<std::uint32_t> loweredFunctions_;
  const MirFunction *currentFunction_ = nullptr;
  const HirFunction *currentHirFunction_ = nullptr;
  const HirFunction *zenoEntry_ = nullptr;
  std::optional<MirLocalId> borrowReturnLocal_;
  std::ostringstream *body_ = nullptr;
  std::uint32_t temporary_ = 0;
  std::uint32_t stringConstantCounter_ = 0;
  std::uint32_t failureCounter_ = 0;
  std::uint32_t panicInfoCounter_ = 0;
  std::set<std::uint32_t> activeAliasTypes_;
  // Parameter locals that are received through a caller-owned pointer instead
  // of a by-value alloca.  Maps MIR local id -> incoming LLVM argument name.
  std::map<std::uint32_t, std::string> indirectParameterLocals_;
  // Non-view SharedBorrow / MutableBorrow locals backed by `alloca ptr` slots
  // storing the address of the borrowed place.
  std::set<std::uint32_t> borrowAliasLocals_;
  std::optional<std::uint32_t> pendingAliasBindingLocal_;
  std::set<std::string> emittedShimHelpers_;
  std::map<std::string, std::vector<const HirFunction *>> interfaceMethodGroups_;
  std::map<std::pair<std::string, std::string>, const HirFunction *>
      implMethodLookup_;
  std::map<std::pair<std::string, std::string>, std::string> vtableSymbols_;

  static bool isExportedFunction(const HirFunction &function) {
    if (function.exportedSymbol)
      return true;
    return std::any_of(
        function.annotations.begin(), function.annotations.end(),
        [](const HirAnnotation &annotation) {
          return annotation.kind == HirAnnotationKind::Export;
        });
  }

  std::string functionName(const HirFunction &function) {
    // A bridge publishes its own wrapper and calls the internal symbol.
    if (function.abi == HirAbi::C && function.exportedSymbol)
      return llvmName(*function.exportedSymbol);
    if (&function == zenoEntry_)
      return llvmName("zeno.main");
    if (!function.isExtern && function.abi == HirAbi::Zeno &&
        !isExportedFunction(function) &&
        function.name.find('.') == std::string::npos &&
        !function.name.starts_with("__zeno_")) {
      std::string qualified;
      for (const auto &segment : module_.hir.path.segments) {
        if (segment.empty())
          continue;
        if (!qualified.empty())
          qualified.push_back('.');
        qualified += segment;
      }
      if (!qualified.empty())
        return llvmName(qualified + "." + function.name);
    }
    return llvmName(function.name);
  }

  bool shimNeedsInternalLinkage(const std::string &name) const {
    if (name.starts_with("__zeno_") && !name.starts_with("__zeno_example_"))
      return true;
    const std::string base = normalizedBuiltinName(name);
    if (base == "Vec.push" || base == "Vec.pop" || base == "Vec.get" ||
        base == "Vec.at" || base == "Vec.atMut" || base == "Vec.empty" ||
        base == "Vec.withCapacity" || base == "Vec.withCapacityIn" ||
        base == "Vec.append" || base == "Vec.removeAt" ||
        base == "Vec.replaceAt" || base == "Vec.swap" ||
        base == "Vec.extendFromSlice" || base == "String.pushFormat" ||
        base == "Slice.at" || base == "Slice.get" || base == "Slice.slice" ||
        base == "Slice.dropFirst" || base == "Slice.startsWith" ||
        base == "Text.dropFirst" || base == "Text.slice" ||
        base == "Array.len" || base == "Array.view" ||
        base == "core.mem.replace" || base == "std.fs.readDir" ||
        base.starts_with("Map.") || base.starts_with("Set.") ||
        base.starts_with("Box.") || base.starts_with("Shared.") ||
        base.starts_with("Mutex") || base.starts_with("Arena") ||
        base.starts_with("Thread") || base.starts_with("Task"))
      return true;
    return false;
  }

  std::string shimDefinitionPrefix(const HirFunction &function) const {
    if (shimNeedsInternalLinkage(function.name))
      return "define private ";
    return "define linkonce_odr ";
  }

  bool isCommandDeclaration(const HirDeclaration *declaration) const {
    if (declaration == nullptr)
      return false;
    if (declaration->name != "Command" &&
        !declaration->name.starts_with("Command$"))
      return false;
    const auto *structure =
        std::get_if<HirStructDeclaration>(&declaration->payload);
    return structure != nullptr && structure->fields.empty() &&
           structure->genericParameters.empty();
  }

  bool isCommandType(HirTypeId id) {
    id = resolveAliasType(id);
    const auto *type = module_.hir.find(id);
    if (type == nullptr)
      return false;
    const auto *named = std::get_if<HirNamedType>(&type->payload);
    if (named == nullptr)
      return false;
    return isCommandDeclaration(module_.hir.find(named->declaration));
  }

  std::string addStringConstant(std::string_view contents) {
    const std::string key(contents);
    if (const auto found = stringGlobals_.find(key);
        found != stringGlobals_.end())
      return found->second;
    const std::string name =
        "@.zeno.str." + std::to_string(stringConstantCounter_++);
    std::ostringstream escaped;
    for (const unsigned char value : contents) {
      if (value == '\\' || value == '"' || value < 0x20U || value >= 0x7fU) {
        escaped << '\\' << std::uppercase << std::hex << std::setw(2)
                << std::setfill('0') << static_cast<unsigned>(value)
                << std::nouppercase << std::dec << std::setfill(' ');
      } else {
        escaped << static_cast<char>(value);
      }
    }
    globals_ << name << " = private unnamed_addr constant ["
             << contents.size() + 1 << " x i8] c\"" << escaped.str()
             << "\\00\"\n";
    stringGlobals_.emplace(key, name);
    return name;
  }

  std::string addPanicInfo(std::string_view message, const SourceSpan &span) {
    const std::string messageName = addStringConstant(message);
    const std::string file = span.file.empty() ? "<unknown>" : span.file;
    const std::string fileConstant = addStringConstant(file);
    const std::string function =
        currentHirFunction_ == nullptr ? std::string() : currentHirFunction_->name;
    const std::string functionConstant =
        addStringConstant(function.empty() ? "<function>" : function);
    const std::size_t functionLength =
        function.empty() ? std::string_view("<function>").size()
                         : function.size();
    const std::string name =
        "@.zeno.panic." + std::to_string(panicInfoCounter_++);
    globals_ << name
             << " = private constant { i32, i32, { ptr, i64 }, { { ptr, i64 }, "
                "{ ptr, i64 }, i32, i32 } } { i32 1, i32 0, { ptr, i64 } { ptr "
             << messageName << ", i64 " << message.size()
             << " }, { { ptr, i64 }, { ptr, i64 }, i32, i32 } { { ptr, i64 } { "
                "ptr "
             << fileConstant << ", i64 " << file.size()
             << " }, { ptr, i64 } { ptr " << functionConstant << ", i64 "
             << functionLength << " }, i32 " << span.begin.line << ", i32 "
             << span.begin.column << " } }\n";
    return name;
  }

  std::string recordFailure(std::string message, const SourceSpan &span,
                            std::string *continuation = nullptr) {
    const std::string label =
        "zeno.chk.fail." + std::to_string(failureCounter_++);
    pendingFailures_.push_back({label, std::move(message), span});
    if (continuation != nullptr)
      *continuation = "zeno.chk.ok." + std::to_string(failureCounter_++);
    return label;
  }

  void ensureDeclaration(std::string_view key, std::string declaration) {
    if (declaredSymbols_.insert(std::string(key)).second)
      declarations_ << declaration << "\n";
  }

  void emitCheckedBranch(std::string condition, std::string message,
                         const SourceSpan &span) {
    const std::string fail = recordFailure(std::move(message), span);
    const std::string cont =
        "zeno.chk.ok." + std::to_string(failureCounter_++);
    *body_ << "  br i1 " << condition << ", label %" << fail << ", label %"
           << cont << "\n" << cont << ":\n";
  }

  void diagnose(LlvmLoweringDiagnosticCode code, const SourceSpan &span,
                std::string message) {
    diagnostics_.push_back(
        {code, span,
         currentFunction_ == nullptr
             ? std::nullopt
             : std::optional<HirFunctionId>{currentFunction_->hirFunction},
         std::move(message)});
  }

  std::string temporary() { return "%v" + std::to_string(temporary_++); }

  enum class WrapperKind { None, Box, Shared, MutexGuard, Mutex };
  enum class TaggedEnumKind { None, Option, Result };

  HirTypeId resolveAliasType(HirTypeId id) {
    std::set<std::uint32_t> seen;
    while (id.valid() && seen.insert(id.value).second) {
      const auto *type = module_.hir.find(id);
      if (type == nullptr)
        break;
      const auto *named = std::get_if<HirNamedType>(&type->payload);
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

  std::string declarationBaseName(const HirDeclaration *declaration) const {
    if (declaration == nullptr)
      return {};
    std::string name = leafName(declaration->name);
    for (;;) {
      std::size_t marker = std::string::npos;
      for (const char separator : {'$', '#'}) {
        const std::size_t position = name.rfind(separator);
        if (position == std::string::npos || position + 1 >= name.size())
          continue;
        const bool digits = std::all_of(
            name.begin() + position + 1, name.end(),
            [](unsigned char value) { return std::isdigit(value) != 0; });
        if (digits)
          marker = position;
      }
      if (marker == std::string::npos)
        break;
      name.resize(marker);
    }
    return name;
  }

  std::string namedDeclarationBaseName(HirTypeId id) {
    id = resolveAliasType(id);
    const auto *type = module_.hir.find(id);
    if (type == nullptr)
      return {};
    const auto *named = std::get_if<HirNamedType>(&type->payload);
    if (named == nullptr)
      return {};
    return declarationBaseName(module_.hir.find(named->declaration));
  }

  bool isArenaAllocatorType(HirTypeId id) {
    return namedDeclarationBaseName(id) == "ArenaAllocator";
  }

  bool isArenaRefType(HirTypeId id) {
    return namedDeclarationBaseName(id) == "ArenaRef";
  }

  bool isThreadHandleType(HirTypeId id) {
    return namedDeclarationBaseName(id) == "ThreadHandle";
  }

  HirBuiltinTypeRole builtinRoleOf(HirTypeId id) {
    id = resolveAliasType(id);
    const auto *type = module_.hir.find(id);
    if (type == nullptr)
      return HirBuiltinTypeRole::None;
    const auto *named = std::get_if<HirNamedType>(&type->payload);
    if (named == nullptr)
      return HirBuiltinTypeRole::None;
    const auto *declaration = module_.hir.find(named->declaration);
    if (declaration == nullptr)
      return HirBuiltinTypeRole::None;
    const auto *structure =
        std::get_if<HirStructDeclaration>(&declaration->payload);
    if (structure != nullptr) {
      if (structure->builtinRole != HirBuiltinTypeRole::None)
        return structure->builtinRole;
    }
    if (std::holds_alternative<HirEnumDeclaration>(declaration->payload)) {
      const std::string name = declarationBaseName(declaration);
      if (name == "Option")
        return HirBuiltinTypeRole::Option;
      if (name == "Result")
        return HirBuiltinTypeRole::Result;
    }
    const std::string name = declarationBaseName(declaration);
    if (name == "Text")
      return HirBuiltinTypeRole::Text;
    if (name == "String")
      return HirBuiltinTypeRole::String;
    if (name == "Slice")
      return HirBuiltinTypeRole::Slice;
    if (name == "MutSlice")
      return HirBuiltinTypeRole::MutSlice;
    if (name == "Map")
      return HirBuiltinTypeRole::Map;
    if (name == "MapSlot")
      return HirBuiltinTypeRole::MapSlot;
    if (name == "Box")
      return HirBuiltinTypeRole::Box;
    if (name == "Shared")
      return HirBuiltinTypeRole::Shared;
    if (name == "MutexGuard")
      return HirBuiltinTypeRole::MutexGuard;
    if (name == "Mutex")
      return HirBuiltinTypeRole::Mutex;
    if (name == "Vec")
      return HirBuiltinTypeRole::Vec;
    if (name == "Buffer")
      return HirBuiltinTypeRole::Buffer;
    if (name == "Option")
      return HirBuiltinTypeRole::Option;
    if (name == "Result")
      return HirBuiltinTypeRole::Result;
    return HirBuiltinTypeRole::None;
  }

  TaggedEnumKind taggedEnumKind(HirTypeId id) {
    id = resolveAliasType(id);
    const auto *type = module_.hir.find(id);
    if (type == nullptr)
      return TaggedEnumKind::None;
    const auto *named = std::get_if<HirNamedType>(&type->payload);
    if (named == nullptr)
      return TaggedEnumKind::None;
    const auto *declaration = module_.hir.find(named->declaration);
    if (declaration == nullptr)
      return TaggedEnumKind::None;
    if (std::holds_alternative<HirEnumDeclaration>(declaration->payload)) {
      const std::string name = leafName(declaration->name);
      if (name == "Option")
        return TaggedEnumKind::Option;
      if (name == "Result")
        return TaggedEnumKind::Result;
      return TaggedEnumKind::None;
    }
    const auto role = builtinRoleOf(id);
    if (role == HirBuiltinTypeRole::Option)
      return TaggedEnumKind::Option;
    if (role == HirBuiltinTypeRole::Result)
      return TaggedEnumKind::Result;
    return TaggedEnumKind::None;
  }

  WrapperKind wrapperKindOf(HirTypeId id) {
    switch (builtinRoleOf(id)) {
    case HirBuiltinTypeRole::Box:
      return WrapperKind::Box;
    case HirBuiltinTypeRole::Shared:
      return WrapperKind::Shared;
    case HirBuiltinTypeRole::MutexGuard:
      return WrapperKind::MutexGuard;
    case HirBuiltinTypeRole::Mutex:
      return WrapperKind::Mutex;
    default:
      return WrapperKind::None;
    }
  }

  static bool isSliceRole(HirBuiltinTypeRole role) {
    return role == HirBuiltinTypeRole::Text ||
           role == HirBuiltinTypeRole::Slice ||
           role == HirBuiltinTypeRole::MutSlice;
  }

  bool isStringBufferType(HirTypeId id) {
    if (builtinRoleOf(id) == HirBuiltinTypeRole::String)
      return true;
    return namedDeclarationBaseName(id) == "String";
  }

  bool isVectorType(HirTypeId id) {
    const auto role = builtinRoleOf(id);
    if (role == HirBuiltinTypeRole::Vec || role == HirBuiltinTypeRole::Buffer)
      return true;
    const std::string name = namedDeclarationBaseName(id);
    return name == "Vec" || name == "Buffer";
  }

  bool isHashMapType(HirTypeId id) {
    return builtinRoleOf(id) == HirBuiltinTypeRole::Map ||
           namedDeclarationBaseName(id) == "Map";
  }

  bool isMapSlotType(HirTypeId id) {
    return builtinRoleOf(id) == HirBuiltinTypeRole::MapSlot ||
           namedDeclarationBaseName(id) == "MapSlot";
  }

  bool isOwnedBufferType(HirTypeId id) {
    return isStringBufferType(id) || isVectorType(id) || isHashMapType(id);
  }

  bool isMoveOnlyStorageType(HirTypeId id) {
    if (isOwnedBufferType(id) || isArenaAllocatorType(id))
      return true;
    const WrapperKind wrapper = wrapperKindOf(id);
    return wrapper == WrapperKind::Box || wrapper == WrapperKind::Shared ||
           wrapper == WrapperKind::Mutex || wrapper == WrapperKind::MutexGuard;
  }

  static bool placeHasDeref(const MirPlace &place) {
    return std::any_of(place.projections.begin(), place.projections.end(),
                       [](const MirProjection &projection) {
                         return std::holds_alternative<MirDerefProjection>(
                             projection);
                       });
  }

  // Extracts the generic type arguments of a named aggregate type.
  std::vector<HirTypeId> namedTypeArguments(HirTypeId id) {
    id = resolveAliasType(id);
    const auto *type = module_.hir.find(id);
    if (type == nullptr)
      return {};
    const auto *named = std::get_if<HirNamedType>(&type->payload);
    if (named == nullptr)
      return {};
    return genericTypeArguments(*named);
  }

  std::vector<HirTypeId> structFieldTypes(HirTypeId id) {
    id = resolveAliasType(id);
    const auto *type = module_.hir.find(id);
    if (type == nullptr)
      return {};
    const auto *named = std::get_if<HirNamedType>(&type->payload);
    if (named == nullptr)
      return {};
    const auto *declaration = module_.hir.find(named->declaration);
    if (declaration == nullptr)
      return {};
    const auto *structure =
        std::get_if<HirStructDeclaration>(&declaration->payload);
    if (structure == nullptr)
      return {};
    auto fields = structure->fields;
    std::sort(fields.begin(), fields.end(),
              [](const auto &left, const auto &right) {
                return left.index < right.index;
              });
    std::vector<HirTypeId> result;
    result.reserve(fields.size());
    for (const auto &field : fields)
      result.push_back(field.type);
    return result;
  }

  std::vector<HirTypeId> genericTypeArguments(const HirNamedType &named) {
    std::vector<HirTypeId> result;
    for (const auto &argument : named.arguments) {
      if (const auto *type = std::get_if<HirTypeGenericArgument>(&argument))
        result.push_back(type->type);
    }
    return result;
  }

  std::optional<HirTypeId> wrapperInnerType(HirTypeId id) {
    id = resolveAliasType(id);
    const auto *type = module_.hir.find(id);
    if (type == nullptr)
      return std::nullopt;
    const auto *named = std::get_if<HirNamedType>(&type->payload);
    if (named == nullptr)
      return std::nullopt;
    const auto arguments = genericTypeArguments(*named);
    if (!arguments.empty())
      return arguments.front();
    const auto *declaration = module_.hir.find(named->declaration);
    if (declaration == nullptr)
      return std::nullopt;
    const auto *structure =
        std::get_if<HirStructDeclaration>(&declaration->payload);
    if (structure == nullptr)
      return std::nullopt;
    for (const auto &field : structure->fields)
      if (field.name == "value")
        return field.type;
    if (!structure->fields.empty())
      return structure->fields.front().type;
    return std::nullopt;
  }

  struct TaggedPayloadTypes {
    std::optional<HirTypeId> first;
    std::optional<HirTypeId> second;
  };

  TaggedPayloadTypes taggedPayloadTypes(HirTypeId id, TaggedEnumKind kind) {
    TaggedPayloadTypes result;
    id = resolveAliasType(id);
    const auto *type = module_.hir.find(id);
    if (type == nullptr)
      return result;
    const auto *named = std::get_if<HirNamedType>(&type->payload);
    if (named == nullptr)
      return result;
    const auto arguments = genericTypeArguments(*named);
    if (kind == TaggedEnumKind::Option) {
      if (!arguments.empty())
        result.first = arguments[0];
      else if (const auto inner = wrapperInnerType(id))
        result.first = *inner;
    } else if (kind == TaggedEnumKind::Result) {
      if (arguments.size() >= 2) {
        result.first = arguments[0];
        result.second = arguments[1];
      } else if (arguments.size() == 1) {
        result.first = arguments[0];
      }
    }
    const auto *declaration = module_.hir.find(named->declaration);
    if (declaration == nullptr)
      return result;
    if (const auto *enumeration =
            std::get_if<HirEnumDeclaration>(&declaration->payload)) {
      for (const auto &variant : enumeration->variants) {
        if (variant.fields.empty())
          continue;
        if (kind == TaggedEnumKind::Option && variant.name == "Some" &&
            !result.first)
          result.first = variant.fields.front().type;
        if (kind == TaggedEnumKind::Result) {
          if (variant.name == "Ok" && !result.first)
            result.first = variant.fields.front().type;
          if (variant.name == "Err" && !result.second)
            result.second = variant.fields.front().type;
        }
      }
    }
    if (const auto *structure =
            std::get_if<HirStructDeclaration>(&declaration->payload)) {
      if (kind == TaggedEnumKind::Option && !result.first) {
        for (const auto &field : structure->fields)
          if (field.name == "value" || flagFirstStructField(field, structure))
            result.first = field.type;
      }
      if (kind == TaggedEnumKind::Result) {
        std::vector<const HirFieldDeclaration *> fields;
        for (const auto &field : structure->fields)
          fields.push_back(&field);
        std::sort(fields.begin(), fields.end(),
                  [](const auto *left, const auto *right) {
                    return left->index < right->index;
                  });
        if (fields.size() >= 1 && !result.first)
          result.first = fields[0]->type;
        if (fields.size() >= 2 && !result.second)
          result.second = fields[1]->type;
      }
    }
    return result;
  }

  static bool flagFirstStructField(const HirFieldDeclaration &field,
                                   const HirStructDeclaration *structure) {
    for (const auto &candidate : structure->fields)
      if (candidate.index < field.index)
        return false;
    return true;
  }

  HirTypeId findPrimitiveType(HirPrimitiveKind kind) {
    for (const auto &type : module_.hir.types) {
      if (const auto *primitive =
              std::get_if<HirPrimitiveType>(&type.payload);
          primitive != nullptr && primitive->kind == kind)
        return type.id;
    }
    return {};
  }

  HirTypeId sliceElementType(HirTypeId id) {
    id = resolveAliasType(id);
    const auto *type = module_.hir.find(id);
    if (type == nullptr)
      return {};
    if (const auto *slice = std::get_if<HirSliceType>(&type->payload))
      return slice->element;
    if (const auto *primitive =
            std::get_if<HirPrimitiveType>(&type->payload)) {
      if (primitive->kind == HirPrimitiveKind::String)
        return findPrimitiveType(HirPrimitiveKind::U8);
    }
    const auto role = builtinRoleOf(id);
    if (role == HirBuiltinTypeRole::Text)
      return findPrimitiveType(HirPrimitiveKind::U8);
    if (role == HirBuiltinTypeRole::Slice ||
        role == HirBuiltinTypeRole::MutSlice) {
      const auto *named = std::get_if<HirNamedType>(&type->payload);
      if (named != nullptr) {
        const auto arguments = genericTypeArguments(*named);
        if (!arguments.empty())
          return arguments.front();
      }
    }
    return {};
  }

  static std::uint64_t alignUp(std::uint64_t value, std::uint64_t alignment) {
    if (alignment <= 1)
      return value;
    return (value + alignment - 1) / alignment * alignment;
  }

  std::pair<std::uint64_t, std::uint64_t>
  typeSizeAlign(HirTypeId id, const SourceSpan &span,
                std::set<std::uint32_t> &active) {
    const auto *node = module_.hir.find(id);
    if (node == nullptr)
      return {8, 8};
    if (!active.insert(id.value).second)
      return {8, 8};
    const auto finish = [&](std::pair<std::uint64_t, std::uint64_t> value) {
      active.erase(id.value);
      return value;
    };
    return std::visit(
        [&](const auto &payload) -> std::pair<std::uint64_t, std::uint64_t> {
          using Payload = std::decay_t<decltype(payload)>;
          if constexpr (std::is_same_v<Payload, HirPrimitiveType>) {
            switch (payload.kind) {
            case HirPrimitiveKind::Unit:
            case HirPrimitiveKind::Never:
              return finish({0, 1});
            case HirPrimitiveKind::Bool:
            case HirPrimitiveKind::I8:
            case HirPrimitiveKind::U8:
              return finish({1, 1});
            case HirPrimitiveKind::I16:
            case HirPrimitiveKind::U16:
              return finish({2, 2});
            case HirPrimitiveKind::Char:
            case HirPrimitiveKind::I32:
            case HirPrimitiveKind::U32:
            case HirPrimitiveKind::F32:
              return finish({4, 4});
            case HirPrimitiveKind::I64:
            case HirPrimitiveKind::U64:
            case HirPrimitiveKind::F64:
              return finish({8, 8});
            case HirPrimitiveKind::I128:
            case HirPrimitiveKind::U128:
              return finish({16, 16});
            case HirPrimitiveKind::String:
              return finish({16, 8});
            }
          } else if constexpr (std::is_same_v<Payload, HirTupleType>) {
            std::uint64_t offset = 0;
            std::uint64_t alignment = 1;
            for (const auto element : payload.elements) {
              const auto [size, align] = typeSizeAlign(element, span, active);
              alignment = std::max(alignment, align);
              offset = alignUp(offset, align) + size;
            }
            return finish({alignUp(offset, alignment), alignment});
          } else if constexpr (std::is_same_v<Payload, HirArrayType>) {
            const auto [size, align] =
                typeSizeAlign(payload.element, span, active);
            return finish({size * payload.length, align});
          } else if constexpr (std::is_same_v<Payload, HirSliceType>) {
            return finish({16, 8});
          } else if constexpr (std::is_same_v<Payload, HirReferenceType>) {
            return finish({8, 8});
          } else if constexpr (std::is_same_v<Payload, HirFunctionType>) {
            return finish({8, 8});
          } else if constexpr (std::is_same_v<Payload, HirNamedType>) {
            const auto *declaration = module_.hir.find(payload.declaration);
            if (declaration != nullptr) {
              if (const auto *alias =
                      std::get_if<HirTypeAliasDeclaration>(
                          &declaration->payload)) {
                if (active.contains(alias->target.value))
                  return finish({8, 8});
                return typeSizeAlign(alias->target, span, active);
              }
            }
            const auto role = builtinRoleOf(id);
            if (isSliceRole(role))
              return finish({16, 8});
            if (isDynInterfaceType(id))
              return finish({16, 8});
            if (isCommandType(id))
              return finish({8, 8});
            if (role == HirBuiltinTypeRole::String || isStringBufferType(id))
              return finish({56, 8});
            if (role == HirBuiltinTypeRole::Vec ||
                role == HirBuiltinTypeRole::Buffer || isVectorType(id))
              return finish({72, 8});
            if (role == HirBuiltinTypeRole::Map || isHashMapType(id))
              return finish({160, 8});
            if (role == HirBuiltinTypeRole::MapSlot || isMapSlotType(id))
              return finish({8, 8});
            if (isArenaAllocatorType(id) || isArenaRefType(id))
              return finish({8, 8});
            if (isThreadHandleType(id))
              return finish({16, 8});
            if (role == HirBuiltinTypeRole::Box)
              return finish({48, 8});
            if (role == HirBuiltinTypeRole::Shared)
              return finish({8, 8});
            if (role == HirBuiltinTypeRole::MutexGuard)
              return finish({16, 8});
            if (role == HirBuiltinTypeRole::Mutex) {
              const auto inner = wrapperInnerType(id);
              const auto [size, align] =
                  inner ? typeSizeAlign(*inner, span, active)
                        : std::pair<std::uint64_t, std::uint64_t>{0, 1};
              const std::uint64_t total =
                  alignUp(alignUp(8, align) + size, std::max<std::uint64_t>(8, align));
              return finish({total, std::max<std::uint64_t>(8, align)});
            }
            const auto tagged = taggedEnumKind(id);
            if (tagged != TaggedEnumKind::None) {
              const auto payloads = taggedPayloadTypes(id, tagged);
              std::uint64_t offset = 1;
              std::uint64_t alignment = 1;
              const auto addField = [&](std::optional<HirTypeId> field) {
                if (!field)
                  return;
                const auto [size, align] = typeSizeAlign(*field, span, active);
                alignment = std::max(alignment, align);
                offset = alignUp(offset, align) + size;
              };
              addField(payloads.first);
              if (tagged == TaggedEnumKind::Result)
                addField(payloads.second);
              return finish({alignUp(offset, alignment), alignment});
            }
            if (declaration == nullptr)
              return finish({8, 8});
            if (const auto *structure =
                    std::get_if<HirStructDeclaration>(&declaration->payload)) {
              std::uint64_t offset = 0;
              std::uint64_t alignment = 1;
              std::vector<const HirFieldDeclaration *> fields;
              for (const auto &field : structure->fields)
                fields.push_back(&field);
              std::sort(fields.begin(), fields.end(),
                        [](const auto *left, const auto *right) {
                          return left->index < right->index;
                        });
              for (const auto *field : fields) {
                const auto [size, align] =
                    typeSizeAlign(field->type, span, active);
                alignment = std::max(alignment, align);
                offset = alignUp(offset, align) + size;
              }
              return finish({alignUp(offset, alignment), alignment});
            }
            if (const auto *enumeration =
                    std::get_if<HirEnumDeclaration>(&declaration->payload)) {
              const auto payloadWords = enumPayloadWords(*enumeration, span);
              if (payloadWords == 0)
                return finish({4, 4});
              return finish({16 + payloadWords * 16, 16});
            }
            return finish({8, 8});
          } else {
            return finish({8, 8});
          }
          return finish({8, 8});
        },
        node->payload);
  }

  std::pair<std::uint64_t, std::uint64_t> typeSizeAlign(HirTypeId id,
                                                         const SourceSpan &span) {
    std::set<std::uint32_t> active;
    return typeSizeAlign(id, span, active);
  }

  static std::string llvmSizeOfExpr(const std::string &type) {
    if (type.empty() || type == "void" || type == "{}" || type == "i8" ||
        type == "i1")
      return "1";
    return "ptrtoint (ptr getelementptr (" + type + ", ptr null, i32 1) to i64)";
  }

  static std::string llvmAlignOfExpr(const std::string &type) {
    if (type.empty() || type == "void" || type == "{}" || type == "i8" ||
        type == "i1")
      return "1";
    return "ptrtoint (ptr getelementptr ({ i1, " + type +
           " }, ptr null, i32 0, i32 1) to i64)";
  }

  const HirType *typeNode(HirTypeId id, const SourceSpan &span) {
    const auto *type = module_.hir.find(id);
    if (type == nullptr)
      diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
               "LLVM lowering could not resolve HIR type " +
                   std::to_string(id.value));
    return type;
  }

  const HirPrimitiveType *primitive(HirTypeId id, const SourceSpan &span) {
    const auto *type = typeNode(id, span);
    return type == nullptr ? nullptr
                           : std::get_if<HirPrimitiveType>(&type->payload);
  }

  bool isUnit(HirTypeId id, const SourceSpan &span) {
    const auto *value = primitive(id, span);
    return value != nullptr && value->kind == HirPrimitiveKind::Unit;
  }

  bool isNever(HirTypeId id, const SourceSpan &span) {
    const auto *value = primitive(id, span);
    return value != nullptr && value->kind == HirPrimitiveKind::Never;
  }

  bool isSignedInteger(HirTypeId id, const SourceSpan &span) {
    const auto *value = primitive(id, span);
    if (value == nullptr)
      return false;
    switch (value->kind) {
    case HirPrimitiveKind::I8:
    case HirPrimitiveKind::I16:
    case HirPrimitiveKind::I32:
    case HirPrimitiveKind::I64:
    case HirPrimitiveKind::I128:
      return true;
    default:
      return false;
    }
  }

  bool isInteger(HirTypeId id, const SourceSpan &span) {
    const auto *value = primitive(id, span);
    if (value == nullptr)
      return false;
    switch (value->kind) {
    case HirPrimitiveKind::Bool:
    case HirPrimitiveKind::Char:
    case HirPrimitiveKind::I8:
    case HirPrimitiveKind::I16:
    case HirPrimitiveKind::I32:
    case HirPrimitiveKind::I64:
    case HirPrimitiveKind::I128:
    case HirPrimitiveKind::U8:
    case HirPrimitiveKind::U16:
    case HirPrimitiveKind::U32:
    case HirPrimitiveKind::U64:
    case HirPrimitiveKind::U128:
      return true;
    default:
      return false;
    }
  }

  bool isFloat(HirTypeId id, const SourceSpan &span) {
    const auto *value = primitive(id, span);
    return value != nullptr && (value->kind == HirPrimitiveKind::F32 ||
                                value->kind == HirPrimitiveKind::F64);
  }

  bool isPointer(HirTypeId id, const SourceSpan &span) {
    const auto *type = typeNode(id, span);
    return type != nullptr &&
           (std::holds_alternative<HirReferenceType>(type->payload) ||
            std::holds_alternative<HirFunctionType>(type->payload));
  }

  const HirEnumDeclaration *enumDeclaration(HirTypeId id,
                                             const SourceSpan &span) {
    id = resolveAliasType(id);
    const auto *type = typeNode(id, span);
    const auto *named =
        type == nullptr ? nullptr : std::get_if<HirNamedType>(&type->payload);
    const auto *declaration =
        named == nullptr ? nullptr : module_.hir.find(named->declaration);
    return declaration == nullptr
               ? nullptr
               : std::get_if<HirEnumDeclaration>(&declaration->payload);
  }

  std::uint64_t storageWords(HirTypeId id, const SourceSpan &span,
                             std::set<std::uint32_t> &active) {
    const auto *type = typeNode(id, span);
    if (type == nullptr)
      return 1;
    if (!active.insert(id.value).second) {
      diagnose(LlvmLoweringDiagnosticCode::UnsupportedType, span,
               "recursive by-value aggregate has no finite LLVM layout");
      return 1;
    }
    const auto finish = [&](std::uint64_t words) {
      active.erase(id.value);
      return words;
    };
    return std::visit(
        Overloaded{
            [&](const HirPrimitiveType &primitive) {
              if (primitive.kind == HirPrimitiveKind::Unit ||
                  primitive.kind == HirPrimitiveKind::Never)
                return finish(std::uint64_t{0});
              if (primitive.kind == HirPrimitiveKind::String)
                return finish(std::uint64_t{2});
              return finish(std::uint64_t{1});
            },
            [&](const HirNamedType &named) {
              if (const auto resolved = resolveAliasType(id);
                  resolved != id) {
                if (active.contains(resolved.value))
                  return finish(std::uint64_t{1});
                return storageWords(resolved, span, active);
              }
              const auto role = builtinRoleOf(id);
              if (isSliceRole(role))
                return finish(std::uint64_t{2});
              if (isDynInterfaceType(id))
                return finish(std::uint64_t{2});
              if (role == HirBuiltinTypeRole::String || isStringBufferType(id))
                return finish(std::uint64_t{4});
              if (role == HirBuiltinTypeRole::Vec ||
                  role == HirBuiltinTypeRole::Buffer || isVectorType(id))
                return finish(std::uint64_t{5});
              if (role == HirBuiltinTypeRole::Map || isHashMapType(id))
                return finish(std::uint64_t{10});
              if (role == HirBuiltinTypeRole::MapSlot || isMapSlotType(id))
                return finish(std::uint64_t{1});
              if (isArenaAllocatorType(id) || isArenaRefType(id))
                return finish(std::uint64_t{1});
              if (isThreadHandleType(id))
                return finish(std::uint64_t{2});
              if (role == HirBuiltinTypeRole::Box)
                return finish(std::uint64_t{3});
              if (role == HirBuiltinTypeRole::Shared)
                return finish(std::uint64_t{1});
              if (role == HirBuiltinTypeRole::MutexGuard)
                return finish(std::uint64_t{2});
              const auto tagged = taggedEnumKind(id);
              if (tagged != TaggedEnumKind::None) {
                const auto payloads = taggedPayloadTypes(id, tagged);
                std::uint64_t words = 1;
                if (payloads.first)
                  words += storageWords(*payloads.first, span, active);
                if (tagged == TaggedEnumKind::Result && payloads.second)
                  words += storageWords(*payloads.second, span, active);
                return finish(std::max<std::uint64_t>(words, 1));
              }
              if (!named.arguments.empty()) {
                diagnose(LlvmLoweringDiagnosticCode::UnsupportedType, span,
                         "generic aggregate reached LLVM layout");
                return finish(std::uint64_t{1});
              }
              const auto *declaration = module_.hir.find(named.declaration);
              if (declaration == nullptr)
                return finish(std::uint64_t{1});
              if (const auto *structure =
                      std::get_if<HirStructDeclaration>(
                          &declaration->payload)) {
                std::uint64_t words = 0;
                for (const auto &field : structure->fields)
                  words += storageWords(field.type, field.span, active);
                return finish(std::max<std::uint64_t>(words, 1));
              }
              if (const auto *enumeration =
                      std::get_if<HirEnumDeclaration>(
                          &declaration->payload)) {
                std::uint64_t payloadWords = 0;
                for (const auto &variant : enumeration->variants) {
                  std::uint64_t variantWords = 0;
                  for (const auto &field : variant.fields)
                    variantWords += storageWords(field.type, field.span, active);
                  payloadWords = std::max(payloadWords, variantWords);
                }
                return finish(1 + payloadWords);
              }
              return finish(std::uint64_t{1});
            },
            [&](const HirTupleType &tuple) {
              std::uint64_t words = 0;
              for (const auto element : tuple.elements)
                words += storageWords(element, span, active);
              return finish(std::max<std::uint64_t>(words, 1));
            },
            [&](const HirArrayType &array) {
              const auto element = storageWords(array.element, span, active);
              if (array.length != 0 &&
                  element > std::numeric_limits<std::uint64_t>::max() /
                                array.length) {
                diagnose(LlvmLoweringDiagnosticCode::UnsupportedType, span,
                         "array layout exceeds stage0 addressable storage");
                return finish(std::uint64_t{1});
              }
              return finish(std::max<std::uint64_t>(element * array.length, 1));
            },
            [&](const HirSliceType &) { return finish(std::uint64_t{2}); },
            [&](const HirReferenceType &) { return finish(std::uint64_t{1}); },
            [&](const HirFunctionType &) { return finish(std::uint64_t{1}); },
            [&](const HirInferredType &) { return finish(std::uint64_t{1}); }},
        type->payload);
  }

  std::uint64_t enumPayloadWords(const HirEnumDeclaration &enumeration,
                                 const SourceSpan &span) {
    std::uint64_t result = 0;
    for (const auto &variant : enumeration.variants) {
      std::uint64_t words = 0;
      std::set<std::uint32_t> active;
      for (const auto &field : variant.fields)
        words += storageWords(field.type, field.span.valid() ? field.span : span,
                              active);
      result = std::max(result, words);
    }
    return result;
  }

  static std::vector<HirFieldDeclaration>
  orderedFields(const HirEnumVariantDeclaration &variant) {
    auto fields = variant.fields;
    std::sort(fields.begin(), fields.end(),
              [](const auto &left, const auto &right) {
                return left.index < right.index;
              });
    return fields;
  }

  std::string variantPayloadType(const HirEnumVariantDeclaration &variant,
                                 const SourceSpan &span) {
    const auto fields = orderedFields(variant);
    std::ostringstream out;
    out << "{ ";
    for (std::size_t index = 0; index < fields.size(); ++index) {
      if (fields[index].index != index)
        diagnose(LlvmLoweringDiagnosticCode::UnsupportedType,
                 fields[index].span,
                 "enum variant field indexes must be contiguous from zero");
      if (index != 0)
        out << ", ";
      out << llvmType(fields[index].type, span);
    }
    out << " }";
    return out.str();
  }

  unsigned integerWidth(HirTypeId id, const SourceSpan &span) {
    const auto *value = primitive(id, span);
    if (value == nullptr)
      return 0;
    switch (value->kind) {
    case HirPrimitiveKind::Bool:
      return 1;
    case HirPrimitiveKind::I8:
    case HirPrimitiveKind::U8:
      return 8;
    case HirPrimitiveKind::I16:
    case HirPrimitiveKind::U16:
      return 16;
    case HirPrimitiveKind::Char:
    case HirPrimitiveKind::I32:
    case HirPrimitiveKind::U32:
      return 32;
    case HirPrimitiveKind::I64:
    case HirPrimitiveKind::U64:
      return 64;
    case HirPrimitiveKind::I128:
    case HirPrimitiveKind::U128:
      return 128;
    default:
      return 0;
    }
  }

  bool typeHasInferred(HirTypeId id, std::set<std::uint32_t> &seen) const {
    if (!id.valid() || !seen.insert(id.value).second)
      return false;
    const auto *node = module_.hir.find(id);
    if (node == nullptr)
      return false;
    return std::visit(
        Overloaded{
            [](const HirPrimitiveType &) { return false; },
            [](const HirInferredType &) { return true; },
            [&](const HirNamedType &named) {
              const auto *decl = module_.hir.find(named.declaration);
              if (decl == nullptr)
                return false;
              if (const auto *alias =
                      std::get_if<HirTypeAliasDeclaration>(&decl->payload))
                return typeHasInferred(alias->target, seen);
              if (const auto *structure =
                      std::get_if<HirStructDeclaration>(&decl->payload)) {
                for (const auto &field : structure->fields)
                  if (typeHasInferred(field.type, seen))
                    return true;
                return false;
              }
              if (const auto *enumeration =
                      std::get_if<HirEnumDeclaration>(&decl->payload)) {
                for (const auto &variant : enumeration->variants)
                  for (const auto &field : variant.fields)
                    if (typeHasInferred(field.type, seen))
                      return true;
                return false;
              }
              return false;
            },
            [&](const HirTupleType &tuple) {
              for (const auto element : tuple.elements)
                if (typeHasInferred(element, seen))
                  return true;
              return false;
            },
            [&](const HirArrayType &array) {
              return typeHasInferred(array.element, seen);
            },
            [&](const HirSliceType &slice) {
              return typeHasInferred(slice.element, seen);
            },
            [&](const HirReferenceType &ref) {
              return typeHasInferred(ref.referent, seen);
            },
            [&](const HirFunctionType &fn) {
              for (const auto param : fn.parameters)
                if (typeHasInferred(param, seen))
                  return true;
              return typeHasInferred(fn.result, seen);
            }},
        node->payload);
  }

  bool declarationHasUnmonomorphizedFields(
      const HirStructDeclaration *structure,
      const HirEnumDeclaration *enumeration) const {
    std::set<std::uint32_t> seen;
    if (structure != nullptr) {
      for (const auto &field : structure->fields)
        if (typeHasInferred(field.type, seen))
          return true;
      return false;
    }
    if (enumeration != nullptr) {
      for (const auto &variant : enumeration->variants)
        for (const auto &field : variant.fields)
          if (typeHasInferred(field.type, seen))
            return true;
      return false;
    }
    return false;
  }

  std::string llvmType(HirTypeId id, const SourceSpan &span,
                       bool functionResult = false) {
    const auto *type = typeNode(id, span);
    if (type == nullptr)
      return "i8";
    return std::visit(
        Overloaded{
            [&](const HirPrimitiveType &value) -> std::string {
              switch (value.kind) {
              case HirPrimitiveKind::Unit:
                return functionResult ? "void" : "{}";
              case HirPrimitiveKind::Bool:
                return "i1";
              case HirPrimitiveKind::Char:
                return "i32";
              case HirPrimitiveKind::I8:
              case HirPrimitiveKind::U8:
                return "i8";
              case HirPrimitiveKind::I16:
              case HirPrimitiveKind::U16:
                return "i16";
              case HirPrimitiveKind::I32:
              case HirPrimitiveKind::U32:
                return "i32";
              case HirPrimitiveKind::I64:
              case HirPrimitiveKind::U64:
                return "i64";
              case HirPrimitiveKind::I128:
              case HirPrimitiveKind::U128:
                return "i128";
              case HirPrimitiveKind::F32:
                return "float";
              case HirPrimitiveKind::F64:
                return "double";
              case HirPrimitiveKind::Never:
                if (functionResult)
                  return "void";
                diagnose(LlvmLoweringDiagnosticCode::UnsupportedType, span,
                         "Never cannot be materialized in a MIR local");
                return "i8";
              case HirPrimitiveKind::String:
                return "{ ptr, i64 }";
              }
              return "i8";
            },
            [&](const HirNamedType &value) -> std::string {
              const auto role = builtinRoleOf(id);
              if (isSliceRole(role))
                return "{ ptr, i64 }";
              if (isDynInterfaceType(id))
                return "{ ptr, ptr }";
              if (role == HirBuiltinTypeRole::String || isStringBufferType(id))
                return std::string(kStringBufferLlvm);
              if (role == HirBuiltinTypeRole::Vec ||
                  role == HirBuiltinTypeRole::Buffer || isVectorType(id))
                return std::string(kVectorLlvm);
              if (role == HirBuiltinTypeRole::Map || isHashMapType(id))
                return std::string(kHashMapLlvm);
              if (role == HirBuiltinTypeRole::MapSlot || isMapSlotType(id))
                return "ptr";
              if (isArenaAllocatorType(id) || isArenaRefType(id))
                return "{ ptr }";
              if (isThreadHandleType(id))
                return "{ ptr, ptr }";
              if (role == HirBuiltinTypeRole::Box)
                return "{ ptr, i64, i64, { ptr, ptr, ptr } }";
              if (role == HirBuiltinTypeRole::Shared)
                return "{ ptr }";
              if (role == HirBuiltinTypeRole::MutexGuard)
                return "{ ptr, ptr }";
              if (role == HirBuiltinTypeRole::Mutex) {
                const auto inner = wrapperInnerType(id);
                return "{ ptr, " +
                       (inner ? llvmType(*inner, span) : std::string("ptr")) +
                       " }";
              }
              const auto tagged = taggedEnumKind(id);
              if (tagged != TaggedEnumKind::None)
                return "%type." + std::to_string(id.value);
              const auto *declaration = module_.hir.find(value.declaration);
              if (declaration != nullptr) {
                if (const auto *alias =
                        std::get_if<HirTypeAliasDeclaration>(
                            &declaration->payload)) {
                  if (!activeAliasTypes_.insert(id.value).second) {
                    diagnose(LlvmLoweringDiagnosticCode::UnsupportedType, span,
                             "recursive HIR type alias has no LLVM layout");
                    return "i8";
                  }
                  const std::string resolved =
                      llvmType(alias->target, span, functionResult);
                  activeAliasTypes_.erase(id.value);
                  return resolved;
                }
                const std::string declarationName =
                    leafName(declaration->name);
                if (declarationName == "USize" ||
                    declarationName == "ISize")
                  return "i64";
              }
              const auto *structure =
                  declaration == nullptr
                      ? nullptr
                      : std::get_if<HirStructDeclaration>(
                            &declaration->payload);
              const auto *enumeration =
                  declaration == nullptr
                      ? nullptr
                      : std::get_if<HirEnumDeclaration>(
                            &declaration->payload);
              if (structure == nullptr && enumeration == nullptr) {
                diagnose(LlvmLoweringDiagnosticCode::UnsupportedType, span,
                         "named type has no struct or enum LLVM layout");
                return "i8";
              }
              const bool generic =
                  (structure != nullptr &&
                   !structure->genericParameters.empty()) ||
                  (enumeration != nullptr &&
                   !enumeration->genericParameters.empty());
              if ((generic || !value.arguments.empty()) &&
                  declarationHasUnmonomorphizedFields(structure, enumeration)) {
                diagnose(LlvmLoweringDiagnosticCode::UnsupportedType, span,
                         "generic aggregate layout requires monomorphized field "
                         "types in semantic MIR");
                return "i8";
              }
              return "%type." + std::to_string(id.value);
            },
            [&](const HirTupleType &value) -> std::string {
              std::ostringstream out;
              out << "{ ";
              for (std::size_t index = 0; index < value.elements.size();
                   ++index) {
                if (index != 0)
                  out << ", ";
                out << llvmType(value.elements[index], span);
              }
              out << " }";
              return out.str();
            },
            [&](const HirArrayType &value) -> std::string {
              return "[" + std::to_string(value.length) + " x " +
                     llvmType(value.element, span) + "]";
            },
            [&](const HirSliceType &) -> std::string {
              return "{ ptr, i64 }";
            },
            [](const HirReferenceType &) -> std::string { return "ptr"; },
            [](const HirFunctionType &) -> std::string { return "ptr"; },
            [&](const HirInferredType &) -> std::string {
              diagnose(LlvmLoweringDiagnosticCode::UnsupportedType, span,
                       "inferred HIR type reached verified LLVM lowering");
              return "i8";
            }},
        type->payload);
  }

  std::string interfaceShortName(std::string_view rawName) const {
    std::string name = normalizedBuiltinName(rawName);
    const std::size_t dot = name.rfind('.');
    if (dot == std::string::npos)
      return {};
    std::string parent = name.substr(0, dot);
    const std::size_t parentDot = parent.rfind('.');
    if (parentDot != std::string::npos)
      parent = parent.substr(parentDot + 1);
    return parent;
  }

  std::string interfaceMethodName(std::string_view rawName) const {
    return methodLeaf(normalizedBuiltinName(rawName));
  }

  std::string dynInterfaceNameOf(HirTypeId id) {
    id = resolveAliasType(id);
    const auto *type = module_.hir.find(id);
    if (type == nullptr)
      return {};
    const auto *named = std::get_if<HirNamedType>(&type->payload);
    if (named == nullptr)
      return {};
    const auto *declaration = module_.hir.find(named->declaration);
    const std::string base = declarationBaseName(declaration);
    if (base.starts_with("dyn "))
      return base.substr(4);
    if (base.starts_with("dyn$"))
      return base.substr(4);
    if (interfaceMethodGroups_.contains(base))
      return base;
    for (const auto &[groupName, methods] : interfaceMethodGroups_) {
      (void)methods;
      if (groupName == base)
        return groupName;
    }
    return {};
  }

  bool isDynInterfaceType(HirTypeId id) {
    return !dynInterfaceNameOf(id).empty();
  }

  std::string concreteTypeName(HirTypeId id) {
    id = resolveAliasType(id);
    const auto *type = module_.hir.find(id);
    if (type == nullptr)
      return "type" + std::to_string(id.value);
    if (const auto *named = std::get_if<HirNamedType>(&type->payload)) {
      const auto *declaration = module_.hir.find(named->declaration);
      const std::string base = declarationBaseName(declaration);
      if (!base.empty())
        return base;
    }
    if (const auto *primitive = std::get_if<HirPrimitiveType>(&type->payload)) {
      switch (primitive->kind) {
      case HirPrimitiveKind::Bool: return "Bool";
      case HirPrimitiveKind::Char: return "Char";
      case HirPrimitiveKind::I8: return "I8";
      case HirPrimitiveKind::I16: return "I16";
      case HirPrimitiveKind::I32: return "I32";
      case HirPrimitiveKind::I64: return "I64";
      case HirPrimitiveKind::I128: return "I128";
      case HirPrimitiveKind::U8: return "U8";
      case HirPrimitiveKind::U16: return "U16";
      case HirPrimitiveKind::U32: return "U32";
      case HirPrimitiveKind::U64: return "U64";
      case HirPrimitiveKind::U128: return "U128";
      case HirPrimitiveKind::F32: return "F32";
      case HirPrimitiveKind::F64: return "F64";
      case HirPrimitiveKind::String: return "Text";
      default: break;
      }
    }
    return "type" + std::to_string(id.value);
  }

  void collectInterfaceInfo() {
    interfaceMethodGroups_.clear();
    implMethodLookup_.clear();
    vtableSymbols_.clear();
    for (const auto &function : module_.hir.functions) {
      if (!function.isInterfaceMethod)
        continue;
      const std::string interface = interfaceShortName(function.name);
      const std::string method = interfaceMethodName(function.name);
      if (interface.empty() || method.empty())
        continue;
      auto &methods = interfaceMethodGroups_[interface];
      if (std::none_of(methods.begin(), methods.end(),
                       [&](const HirFunction *candidate) {
                         return interfaceMethodName(candidate->name) == method;
                       }))
        methods.push_back(&function);
    }
    for (const auto &function : module_.hir.functions) {
      if (function.isInterfaceMethod)
        continue;
      const std::string name = normalizedBuiltinName(function.name);
      const std::size_t dot = name.rfind('.');
      if (dot == std::string::npos)
        continue;
      std::string parent = name.substr(0, dot);
      const std::size_t parentDot = parent.rfind('.');
      if (parentDot != std::string::npos)
        parent = parent.substr(parentDot + 1);
      const std::string method = name.substr(dot + 1);
      if (parent.empty() || method.empty())
        continue;
      auto key = std::make_pair(parent, method);
      if (!implMethodLookup_.contains(key))
        implMethodLookup_[key] = &function;
    }
  }

  std::string emitInterfaceThunk(const std::string &interfaceName,
                                 const HirFunction &interfaceMethod,
                                 const HirFunction &concreteMethod) {
    const std::string symbol = llvmName(".zeno.vtable.thunk." + interfaceName +
                                       "." + interfaceMethod.name);
    if (!emittedShimHelpers_.insert(symbol).second)
      return symbol;
    const bool borrowReturn =
        interfaceMethod.returnMode != HirReturnMode::Owned;
    const std::string resultType =
        borrowReturn ? std::string("ptr")
                     : llvmType(interfaceMethod.returnType, interfaceMethod.span,
                                true);
    std::ostringstream out;
    out << "define linkonce_odr " << resultType << ' ' << symbol
        << "(ptr %arg0";
    for (std::size_t index = 1; index < interfaceMethod.parameters.size();
         ++index)
      out << ", " << parameterLlvmType(interfaceMethod, index) << " %arg"
          << index;
    out << ") {\nentry:\n";
    std::string callArgs = "ptr %arg0";
    if (!concreteMethod.parameters.empty() &&
        !parameterUsesPointerAbi(concreteMethod, 0)) {
      const std::string selfType =
          llvmType(concreteMethod.parameters[0].type, concreteMethod.span);
      out << "  %self = load " << selfType << ", ptr %arg0\n";
      callArgs = selfType + " %self";
    }
    for (std::size_t index = 1; index < interfaceMethod.parameters.size();
         ++index)
      callArgs += ", " + parameterLlvmType(interfaceMethod, index) + " %arg" +
                  std::to_string(index);
    if (resultType == "void") {
      out << "  call void " << functionName(concreteMethod) << "(" << callArgs
          << ")\n  ret void\n}\n\n";
    } else {
      out << "  %result = call " << resultType << ' '
          << functionName(concreteMethod) << "(" << callArgs << ")\n  ret "
          << resultType << " %result\n}\n\n";
    }
    functions_ << out.str();
    return symbol;
  }

  void emitVtables() {
    for (const auto &[interfaceName, methods] : interfaceMethodGroups_) {
      if (methods.empty())
        continue;
      std::set<std::string> concreteNames;
      for (const auto &[key, function] : implMethodLookup_) {
        (void)function;
        const std::string &concrete = key.first;
        const std::string &method = key.second;
        const bool matchesInterfaceMethod =
            std::any_of(methods.begin(), methods.end(),
                        [&](const HirFunction *candidate) {
                          return interfaceMethodName(candidate->name) == method;
                        });
        if (!matchesInterfaceMethod)
          continue;
        const bool implementsAll =
            std::all_of(methods.begin(), methods.end(),
                        [&](const HirFunction *candidate) {
                          return implMethodLookup_.contains(
                              {concrete, interfaceMethodName(candidate->name)});
                        });
        if (implementsAll)
          concreteNames.insert(concrete);
      }
      for (const auto &concrete : concreteNames) {
        std::ostringstream entries;
        entries << "[";
        for (std::size_t index = 0; index < methods.size(); ++index) {
          if (index != 0)
            entries << ", ";
          const auto found = implMethodLookup_.find(
              {concrete, interfaceMethodName(methods[index]->name)});
          if (found != implMethodLookup_.end()) {
            const HirFunction &concreteMethod = *found->second;
            if (!concreteMethod.parameters.empty() &&
                parameterUsesPointerAbi(concreteMethod, 0)) {
              entries << "ptr " << functionName(concreteMethod);
            } else {
              entries << "ptr "
                      << emitInterfaceThunk(interfaceName, *methods[index],
                                            concreteMethod);
            }
          } else {
            entries << "ptr null";
          }
        }
        entries << "]";
        const std::string symbol =
            llvmName(".zeno.vtable." + interfaceName + "." + concrete);
        globals_ << symbol << " = private constant [" << methods.size()
                 << " x ptr] " << entries.str() << "\n";
        vtableSymbols_[{interfaceName, concrete}] = symbol;
      }
    }
  }

  void emitTypeDefinitions() {
    for (const auto &type : module_.hir.types) {
      const auto *named = std::get_if<HirNamedType>(&type.payload);
      if (named == nullptr)
        continue;
      if (const auto *declaration = module_.hir.find(named->declaration);
          declaration != nullptr &&
          std::holds_alternative<HirTypeAliasDeclaration>(
              declaration->payload))
        continue;
      const auto role = builtinRoleOf(type.id);
      if (isSliceRole(role) || isDynInterfaceType(type.id) ||
          role == HirBuiltinTypeRole::Box ||
          role == HirBuiltinTypeRole::Shared ||
          role == HirBuiltinTypeRole::MutexGuard ||
          role == HirBuiltinTypeRole::Mutex ||
          role == HirBuiltinTypeRole::String ||
          role == HirBuiltinTypeRole::Vec ||
          role == HirBuiltinTypeRole::Buffer ||
          role == HirBuiltinTypeRole::Map ||
          role == HirBuiltinTypeRole::MapSlot || isArenaAllocatorType(type.id) ||
          isArenaRefType(type.id) || isThreadHandleType(type.id))
        continue;
      const auto tagged = taggedEnumKind(type.id);
      if (tagged != TaggedEnumKind::None) {
        const auto payloads = taggedPayloadTypes(type.id, tagged);
        typeDefinitions_ << "%type." << type.id.value << " = type { i1";
        if (payloads.first)
          typeDefinitions_ << ", " << llvmType(*payloads.first, type.span);
        if (tagged == TaggedEnumKind::Result && payloads.second)
          typeDefinitions_ << ", " << llvmType(*payloads.second, type.span);
        typeDefinitions_ << " }\n";
        continue;
      }
      const auto *declaration = module_.hir.find(named->declaration);
      if (declaration == nullptr)
        continue;
      const auto *structure =
          std::get_if<HirStructDeclaration>(&declaration->payload);
      const auto *enumeration =
          std::get_if<HirEnumDeclaration>(&declaration->payload);
      if ((structure == nullptr && enumeration == nullptr) ||
          (((structure != nullptr && !structure->genericParameters.empty()) ||
            (enumeration != nullptr &&
             !enumeration->genericParameters.empty()) ||
            !named->arguments.empty()) &&
           declarationHasUnmonomorphizedFields(structure, enumeration))) {
        continue;
      }
      if (isCommandDeclaration(declaration)) {
        typeDefinitions_ << "%type." << type.id.value << " = type "
                         << kCommandLlvm << "\n";
        continue;
      }
      typeDefinitions_ << "%type." << type.id.value << " = type { ";
      if (structure != nullptr) {
        auto fields = structure->fields;
        std::sort(fields.begin(), fields.end(),
                  [](const auto &left, const auto &right) {
                    return left.index < right.index;
                  });
        for (std::size_t index = 0; index < fields.size(); ++index) {
          if (fields[index].index != index)
            diagnose(LlvmLoweringDiagnosticCode::UnsupportedType,
                     fields[index].span,
                     "struct field indexes must be contiguous from zero for "
                     "LLVM layout");
          if (index != 0)
            typeDefinitions_ << ", ";
          typeDefinitions_ << llvmType(fields[index].type, fields[index].span);
        }
      } else {
        typeDefinitions_ << "i32";
        const auto payloadWords = enumPayloadWords(*enumeration, type.span);
        if (payloadWords != 0)
          typeDefinitions_ << ", [" << payloadWords << " x i128]";
      }
      typeDefinitions_ << " }\n";
    }
    if (!module_.hir.types.empty())
      typeDefinitions_ << '\n';
  }

  bool parameterIsReceiverPointer(const HirFunction &function,
                                  std::size_t index) const {
    if (!function.isExtern || index != 0)
      return false;
    const std::string name = normalizedBuiltinName(function.name);
    return name == "Mutex.lock" || name == "Mutex.tryLock";
  }

  // Stage 0 ABI: `mut` parameters (including `mut self`) receive a pointer to
  // caller-owned storage.  Builtin container methods that need a stable
  // receiver address (Mutex.lock) also use the pointer receiver ABI.
  bool parameterUsesPointerAbi(const HirFunction &function,
                               std::size_t index) const {
    if (function.abi != HirAbi::Zeno ||
        index >= function.parameters.size())
      return false;
    const HirParameter &parameter = function.parameters[index];
    if (parameter.access == AccessMode::Write ||
        parameter.access == AccessMode::ReadWrite ||
        parameter.access == AccessMode::BorrowMutable)
      return true;
    return parameterIsReceiverPointer(function, index);
  }

  std::string parameterLlvmType(const HirFunction &function,
                                std::size_t index) {
    if (parameterUsesPointerAbi(function, index))
      return "ptr";
    return llvmType(function.parameters[index].type,
                    function.parameters[index].span);
  }

  std::string functionSignature(const HirFunction &function, bool withNames) {
    std::ostringstream out;
    const std::string resultType =
        function.returnMode == HirReturnMode::Owned
            ? llvmType(function.returnType, function.span, true)
            : std::string("ptr");
    out << resultType << ' ' << functionName(function) << '(';
    for (std::size_t index = 0; index < function.parameters.size(); ++index) {
      if (index != 0)
        out << ", ";
      out << parameterLlvmType(function, index);
      if (withNames)
        out << " %arg" << index;
    }
    out << ')';
    return out.str();
  }

  void validateFunctionInterface(const HirFunction &function) {
    if (!function.genericParameters.empty())
      diagnose(LlvmLoweringDiagnosticCode::InvalidFunctionInterface,
               function.span,
               "generic function reached LLVM lowering before "
               "monomorphization");
    if (function.isAsync)
      diagnose(LlvmLoweringDiagnosticCode::InvalidFunctionInterface,
               function.span,
               "async function requires coroutine ABI lowering before LLVM");
    if (function.parameters.size() > 0 &&
        std::any_of(function.parameters.begin(), function.parameters.end(),
                    [](const HirParameter &parameter) {
                      return parameter.access == AccessMode::BorrowMutable;
                    })) {
      // Mutable borrow is represented by ptr. No unproved LLVM attributes are
      // attached here.
    }
    (void)llvmType(function.returnType, function.span, true);
    for (const auto &parameter : function.parameters)
      (void)llvmType(parameter.type, parameter.span);
  }

  bool emitCompareHelperShim(const HirFunction &function, const std::string &sym,
                             const std::string &name) {
    if (function.parameters.size() != 2)
      return false;
    const std::string rest = name.substr(std::string("__zeno_compare_").size());
    const std::size_t separator = rest.find('_');
    const std::string opText = rest.substr(0, separator);
    int operation = -1;
    try {
      operation = std::stoi(opText);
    } catch (...) {
      return false;
    }
    const HirBinaryOperator op = static_cast<HirBinaryOperator>(operation);
    if (op != HirBinaryOperator::Equal && op != HirBinaryOperator::NotEqual)
      return false;
    std::ostringstream body;
    std::ostringstream *savedBody = body_;
    const std::uint32_t savedTemporary = temporary_;
    const std::uint32_t savedFailure = failureCounter_;
    body_ = &body;
    temporary_ = 0;
    failureCounter_ = 0;
    const std::string leftType =
        llvmType(function.parameters[0].type, function.parameters[0].span);
    const std::string rightType =
        llvmType(function.parameters[1].type, function.parameters[1].span);
    auto eq = emitValueEquals({function.parameters[0].type, leftType, "%arg0"},
                              {function.parameters[1].type, rightType, "%arg1"},
                              function.span);
    if (!eq) {
      body_ = savedBody;
      temporary_ = savedTemporary;
      failureCounter_ = savedFailure;
      return false;
    }
    std::string result = *eq;
    if (op == HirBinaryOperator::NotEqual) {
      result = temporary();
      body << "  " << result << " = xor i1 " << *eq << ", true\n";
    }
    body_ = savedBody;
    temporary_ = savedTemporary;
    failureCounter_ = savedFailure;
    std::ostringstream shim;
    shim << shimDefinitionPrefix(function) << functionSignature(function, true) << " {\nentry:\n"
         << body.str() << "  ret i1 " << result << "\n}\n\n";
    functions_ << shim.str();
    return true;
  }

  bool emitTryHelperShim(const HirFunction &function, const std::string &sym,
                         const std::string &name) {
    if (function.parameters.empty())
      return false;
    if (name.starts_with("__zeno_try_is_ok_")) {
      if (llvmType(function.returnType, function.span, true) != "i1")
        return false;
      const std::string paramType =
          llvmType(function.parameters[0].type, function.parameters[0].span);
      const auto tagged = taggedEnumKind(function.parameters[0].type);
      if (tagged == TaggedEnumKind::None)
        return false;
      functions_ << shimDefinitionPrefix(function) << "i1 " << sym << "("
                 << paramType
                 << " %arg0) {\nentry:\n  %tag = extractvalue " << paramType
                 << " %arg0, 0\n  ret i1 %tag\n}\n\n";
      return true;
    }
    if (name.starts_with("__zeno_try_value_") ||
        name.starts_with("__zeno_try_error_")) {
      const bool error = name.starts_with("__zeno_try_error_");
      const auto tagged = taggedEnumKind(function.parameters[0].type);
      if (tagged == TaggedEnumKind::None)
        return false;
      const std::string paramType =
          llvmType(function.parameters[0].type, function.parameters[0].span);
      const std::string resultType =
          llvmType(function.returnType, function.span, true);
      std::size_t field = 1;
      if (error) {
        if (tagged != TaggedEnumKind::Result)
          return false;
        const auto payloads =
            taggedPayloadTypes(function.parameters[0].type, tagged);
        field = payloads.first ? 2 : 1;
      } else if (tagged == TaggedEnumKind::Result) {
        field = 1;
      }
      if (resultType == "void") {
        functions_ << shimDefinitionPrefix(function) << "void " << sym << "("
                   << paramType
                   << " %arg0) {\nentry:\n  ret void\n}\n\n";
        return true;
      }
      functions_ << shimDefinitionPrefix(function) << resultType << ' ' << sym
                 << "(" << paramType
                 << " %arg0) {\nentry:\n  %value = extractvalue " << paramType
                 << " %arg0, " << field << "\n  ret " << resultType
                 << " %value\n}\n\n";
      return true;
    }
    return false;
  }

  bool emitCtorHelperShim(const HirFunction &function, const std::string &sym,
                          const std::string &name) {
    const bool option = name.starts_with("__zeno_ctor_Option_");
    const bool isResult = name.starts_with("__zeno_ctor_Result_");
    if (!option && !isResult)
      return false;
    const std::size_t prefix =
        option ? std::string("__zeno_ctor_Option_").size()
               : std::string("__zeno_ctor_Result_").size();
    const bool present = name.size() > prefix && name[prefix] == '0';
    const std::string aggregateType =
        llvmType(function.returnType, function.span, true);
    const auto tagged =
        option ? TaggedEnumKind::Option : TaggedEnumKind::Result;
    const auto payloads = taggedPayloadTypes(function.returnType, tagged);
    std::ostringstream shim;
    shim << shimDefinitionPrefix(function) << functionSignature(function, true) << " {\nentry:\n";
    const std::string result = temporary();
    if (option) {
      if (!present) {
        shim << "  ret " << aggregateType << " zeroinitializer\n}\n\n";
        functions_ << shim.str();
        return true;
      }
      shim << "  " << result << " = insertvalue " << aggregateType
           << " zeroinitializer, i1 true, 0\n";
      if (!function.parameters.empty()) {
        const std::string paramType =
            llvmType(function.parameters[0].type, function.parameters[0].span);
        const std::string payload = temporary();
        shim << "  " << payload << " = insertvalue " << aggregateType << ' '
             << result << ", " << paramType << " %arg0, 1\n";
        shim << "  ret " << aggregateType << ' ' << payload << "\n}\n\n";
      } else {
        shim << "  ret " << aggregateType << ' ' << result << "\n}\n\n";
      }
      functions_ << shim.str();
      return true;
    }
    if (present) {
      shim << "  " << result << " = insertvalue " << aggregateType
           << " zeroinitializer, i1 true, 0\n";
      if (!function.parameters.empty()) {
        const std::string paramType =
            llvmType(function.parameters[0].type, function.parameters[0].span);
        const std::string payload = temporary();
        shim << "  " << payload << " = insertvalue " << aggregateType << ' '
             << result << ", " << paramType << " %arg0, 1\n";
        shim << "  ret " << aggregateType << ' ' << payload << "\n}\n\n";
      } else {
        shim << "  ret " << aggregateType << ' ' << result << "\n}\n\n";
      }
      functions_ << shim.str();
      return true;
    }
    if (function.parameters.empty()) {
      shim << "  ret " << aggregateType << " zeroinitializer\n}\n\n";
      functions_ << shim.str();
      return true;
    }
    const std::size_t field = payloads.first ? 2 : 1;
    const std::string paramType =
        llvmType(function.parameters[0].type, function.parameters[0].span);
    shim << "  " << result << " = insertvalue " << aggregateType
         << " zeroinitializer, " << paramType << " %arg0, " << field << "\n"
         << "  ret " << aggregateType << ' ' << result << "\n}\n\n";
    functions_ << shim.str();
    return true;
  }

  std::string shimI64(std::ostringstream &out, int &next,
                      const std::string &value, const std::string &type) {
    if (type == "i64")
      return value;
    const std::string converted = "%z" + std::to_string(next++);
    if (type == "i1" || type == "i8" || type == "i16" || type == "i32") {
      out << "  " << converted << " = zext " << type << ' ' << value
          << " to i64\n";
      return converted;
    }
    if (type == "i128") {
      out << "  " << converted << " = trunc i128 " << value << " to i64\n";
      return converted;
    }
    return value;
  }

  bool emitSliceShim(const HirFunction &function, const std::string &sym,
                     const std::string &name) {
    if (function.parameters.empty())
      return false;
    const HirTypeId receiverTypeId = function.parameters[0].type;
    const std::string method = methodLeaf(name);
    const auto *resolvedReceiver =
        typeNode(resolveAliasType(receiverTypeId), function.span);
    const auto *array = resolvedReceiver == nullptr
                            ? nullptr
                            : std::get_if<HirArrayType>(&resolvedReceiver->payload);
    const bool sliceLike = isSliceLikeType(receiverTypeId, function.span);
    if (array == nullptr && !sliceLike)
      return false;
    const HirTypeId elementType =
        array != nullptr ? array->element : sliceElementType(receiverTypeId);
    if (!elementType.valid())
      return false;
    const std::string elementLlvm = llvmType(elementType, function.span);
    const std::string elementSizeValue = llvmSizeOfExpr(elementLlvm);
    const std::string receiverLlvm = parameterLlvmType(function, 0);
    std::ostringstream out;
    int next = 0;
    const auto tmp = [&]() { return "%z" + std::to_string(next++); };
    out << shimDefinitionPrefix(function) << functionSignature(function, true) << " {\nentry:\n";
    if (array != nullptr) {
      if (method == "len") {
        const std::string resultType =
            llvmType(function.returnType, function.span, true);
        const std::string value = std::to_string(array->length);
        if (resultType == "i64") {
          out << "  ret i64 " << value << "\n}\n\n";
        } else {
          const std::string converted = tmp();
          if (resultType == "i32")
            out << "  " << converted << " = trunc i64 " << value
                << " to i32\n";
          else
            out << "  " << converted << " = trunc i64 " << value << " to "
                << resultType << "\n";
          out << "  ret " << resultType << ' ' << converted << "\n}\n\n";
        }
        functions_ << out.str();
        return true;
      }
      if (method == "view" || method == "viewMut") {
        const std::string arrLlvm =
            llvmType(function.parameters[0].type, function.span);
        if (receiverLlvm == "ptr") {
          const std::string r0 = tmp();
          const std::string r1 = tmp();
          out << "  " << r0
              << " = insertvalue { ptr, i64 } zeroinitializer, ptr %arg0, 0\n"
              << "  " << r1 << " = insertvalue { ptr, i64 } " << r0 << ", i64 "
              << array->length << ", 1\n"
              << "  ret { ptr, i64 } " << r1 << "\n}\n\n";
        } else if (array->length == 0) {
          out << "  ret { ptr, i64 } zeroinitializer\n}\n\n";
        } else {
          ensureDeclaration(
              "@zeno_stage0_allocator_allocate",
              "declare ptr @zeno_stage0_allocator_allocate(i64, i64)");
          const std::string buf = tmp();
          const std::string r0 = tmp();
          const std::string r1 = tmp();
          out << "  " << buf
              << " = call ptr @zeno_stage0_allocator_allocate(i64 "
              << llvmSizeOfExpr(arrLlvm) << ", i64 "
              << llvmAlignOfExpr(arrLlvm) << ")\n"
              << "  store " << arrLlvm << " %arg0, ptr " << buf << "\n"
              << "  " << r0
              << " = insertvalue { ptr, i64 } zeroinitializer, ptr " << buf
              << ", 0\n"
              << "  " << r1 << " = insertvalue { ptr, i64 } " << r0 << ", i64 "
              << array->length << ", 1\n"
              << "  ret { ptr, i64 } " << r1 << "\n}\n\n";
        }
        functions_ << out.str();
        return true;
      }
      if (method == "get" || method == "at") {
        if (function.parameters.size() < 2)
          return false;
        const bool isGet = method == "get";
        const auto tagged = taggedEnumKind(function.returnType);
        if (isGet && tagged != TaggedEnumKind::Option)
          return false;
        const std::string buffer = tmp();
        out << "  " << buffer << " = alloca " << receiverLlvm << "\n"
            << "  store " << receiverLlvm << " %arg0, ptr " << buffer << "\n";
        const std::string index =
            shimI64(out, next, "%arg1", parameterLlvmType(function, 1));
        const std::string inBounds = tmp();
        out << "  " << inBounds << " = icmp ult i64 " << index << ", "
            << array->length << "\n";
        if (isGet) {
          const auto payloads =
              taggedPayloadTypes(function.returnType, TaggedEnumKind::Option);
          const HirTypeId payload =
              payloads.first ? *payloads.first : elementType;
          const std::string payloadLlvm = llvmType(payload, function.span);
          const std::string optionLlvm =
              llvmType(function.returnType, function.span);
          out << "  br i1 " << inBounds
              << ", label %zarr_get_some, label %zarr_get_none\n"
              << "zarr_get_some:\n";
          const std::string ptr = tmp();
          const std::string elem = tmp();
          const std::string o0 = tmp();
          const std::string o1 = tmp();
          out << "  " << ptr << " = getelementptr inbounds " << receiverLlvm
              << ", ptr " << buffer << ", i32 0, i64 " << index << "\n"
              << "  " << elem << " = load " << payloadLlvm << ", ptr " << ptr
              << "\n"
              << "  " << o0 << " = insertvalue " << optionLlvm
              << " zeroinitializer, i1 true, 0\n"
              << "  " << o1 << " = insertvalue " << optionLlvm << ' ' << o0
              << ", " << payloadLlvm << ' ' << elem << ", 1\n"
              << "  ret " << optionLlvm << ' ' << o1 << "\n"
              << "zarr_get_none:\n"
              << "  ret " << optionLlvm << " zeroinitializer\n}\n\n";
        } else {
          const bool borrow = function.returnMode != HirReturnMode::Owned;
          const std::string ptr = tmp();
          out << "  br i1 " << inBounds
              << ", label %zarr_at_ok, label %zarr_at_trap\n"
              << "zarr_at_trap:\n"
              << "  call void @llvm.trap()\n  unreachable\n"
              << "zarr_at_ok:\n";
          ensureDeclaration("@llvm.trap", "declare void @llvm.trap()");
          out << "  " << ptr << " = getelementptr inbounds " << receiverLlvm
              << ", ptr " << buffer << ", i32 0, i64 " << index << "\n";
          if (borrow) {
            out << "  ret ptr " << ptr << "\n}\n\n";
          } else {
            const std::string resultType =
                llvmType(function.returnType, function.span, true);
            const std::string val = tmp();
            out << "  " << val << " = load " << resultType << ", ptr " << ptr
                << "\n  ret " << resultType << ' ' << val << "\n}\n\n";
          }
        }
        functions_ << out.str();
        return true;
      }
      return false;
    }
    const auto loadParts = [&](std::string &data, std::string &length) -> bool {
      if (receiverLlvm == "{ ptr, i64 }") {
        data = tmp();
        length = tmp();
        out << "  " << data
            << " = extractvalue { ptr, i64 } %arg0, 0\n  " << length
            << " = extractvalue { ptr, i64 } %arg0, 1\n";
        return true;
      }
      if (receiverLlvm == "ptr") {
        const std::string dp = tmp();
        const std::string lp = tmp();
        data = tmp();
        length = tmp();
        out << "  " << dp
            << " = getelementptr inbounds { ptr, i64 }, ptr %arg0, i32 0, i32 "
               "0\n  "
            << data << " = load ptr, ptr " << dp << "\n  " << lp
            << " = getelementptr inbounds { ptr, i64 }, ptr %arg0, i32 0, i32 "
               "1\n  "
            << length << " = load i64, ptr " << lp << "\n";
        return true;
      }
      return false;
    };
    if (method == "len" || method == "isEmpty") {
      std::string data;
      std::string length;
      if (!loadParts(data, length))
        return false;
      if (method == "len") {
        const std::string resultType =
            llvmType(function.returnType, function.span, true);
        if (resultType == "i64") {
          out << "  ret i64 " << length << "\n}\n\n";
        } else {
          const std::string res = tmp();
          out << "  " << res << " = trunc i64 " << length << " to " << resultType
              << "\n  ret " << resultType << ' ' << res << "\n}\n\n";
        }
      } else {
        const std::string eq = tmp();
        out << "  " << eq << " = icmp eq i64 " << length
            << ", 0\n  ret i1 " << eq << "\n}\n\n";
      }
      functions_ << out.str();
      return true;
    }
    if (method == "view" || method == "asBytes") {
      const std::string resultType =
          llvmType(function.returnType, function.span, true);
      if (resultType != "{ ptr, i64 }")
        return false;
      if (receiverLlvm == "{ ptr, i64 }") {
        out << "  ret { ptr, i64 } %arg0\n}\n\n";
      } else if (receiverLlvm == "ptr") {
        const std::string loaded = tmp();
        out << "  " << loaded << " = load { ptr, i64 }, ptr %arg0\n"
            << "  ret { ptr, i64 } " << loaded << "\n}\n\n";
      } else {
        return false;
      }
      functions_ << out.str();
      return true;
    }
    if (method == "get" || method == "at" || method == "atMut") {
      if (function.parameters.size() < 2)
        return false;
      const bool isGet = method == "get";
      if (isGet && taggedEnumKind(function.returnType) != TaggedEnumKind::Option)
        return false;
      if (method == "atMut" && receiverLlvm != "ptr")
        return false;
      std::string data;
      std::string length;
      if (!loadParts(data, length))
        return false;
      const std::string index =
          shimI64(out, next, "%arg1", parameterLlvmType(function, 1));
      if (isGet) {
        const auto payloads =
            taggedPayloadTypes(function.returnType, TaggedEnumKind::Option);
        const HirTypeId payload =
            payloads.first ? *payloads.first : elementType;
        const std::string payloadLlvm = llvmType(payload, function.span);
        const std::string optionLlvm =
            llvmType(function.returnType, function.span);
        const std::string inBounds = tmp();
        out << "  " << inBounds << " = icmp ult i64 " << index << ", " << length
            << "\n  br i1 " << inBounds
            << ", label %zs_get_some, label %zs_get_none\n"
            << "zs_get_some:\n";
        const std::string ptr = tmp();
        const std::string elem = tmp();
        const std::string o0 = tmp();
        const std::string o1 = tmp();
        out << "  " << ptr << " = getelementptr inbounds " << payloadLlvm
            << ", ptr " << data << ", i64 " << index << "\n  " << elem
            << " = load " << payloadLlvm << ", ptr " << ptr << "\n  " << o0
            << " = insertvalue " << optionLlvm
            << " zeroinitializer, i1 true, 0\n  " << o1
            << " = insertvalue " << optionLlvm << ' ' << o0 << ", "
            << payloadLlvm << ' ' << elem << ", 1\n  ret " << optionLlvm << ' '
            << o1 << "\nzs_get_none:\n  ret " << optionLlvm
            << " zeroinitializer\n}\n\n";
      } else {
        const bool borrow = function.returnMode != HirReturnMode::Owned;
        const std::string ptr = tmp();
        out << "  " << ptr << " = getelementptr inbounds " << elementLlvm
            << ", ptr " << data << ", i64 " << index << "\n";
        if (borrow) {
          out << "  ret ptr " << ptr << "\n}\n\n";
        } else {
          const std::string resultType =
              llvmType(function.returnType, function.span, true);
          const std::string val = tmp();
          out << "  " << val << " = load " << resultType << ", ptr " << ptr
              << "\n  ret " << resultType << ' ' << val << "\n}\n\n";
        }
      }
      functions_ << out.str();
      return true;
    }
    if (method == "slice" || method == "subslice") {
      if (function.parameters.size() != 3)
        return false;
      std::string data;
      std::string length;
      if (!loadParts(data, length))
        return false;
      const std::string start =
          shimI64(out, next, "%arg1", parameterLlvmType(function, 1));
      const std::string end =
          shimI64(out, next, "%arg2", parameterLlvmType(function, 2));
      std::string byteStart = start;
      if (elementSizeValue != "1") {
        byteStart = tmp();
        out << "  " << byteStart << " = mul i64 " << start << ", "
            << elementSizeValue << "\n";
      }
      const std::string newData = tmp();
      const std::string newLen = tmp();
      const std::string r0 = tmp();
      const std::string r1 = tmp();
      out << "  " << newData << " = getelementptr inbounds i8, ptr " << data
          << ", i64 " << byteStart << "\n  " << newLen << " = sub i64 " << end
          << ", " << start << "\n  " << r0
          << " = insertvalue { ptr, i64 } zeroinitializer, ptr " << newData
          << ", 0\n  " << r1 << " = insertvalue { ptr, i64 } " << r0 << ", i64 "
          << newLen << ", 1\n  ret { ptr, i64 } " << r1 << "\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (method == "dropFirst") {
      if (function.parameters.size() != 2)
        return false;
      std::string data;
      std::string length;
      if (!loadParts(data, length))
        return false;
      const std::string count =
          shimI64(out, next, "%arg1", parameterLlvmType(function, 1));
      const std::string clamp = tmp();
      const std::string n = tmp();
      std::string byteCount = n;
      out << "  " << clamp << " = icmp ugt i64 " << count << ", " << length
          << "\n  " << n << " = select i1 " << clamp << ", i64 " << length
          << ", i64 " << count << "\n";
      if (elementSizeValue != "1") {
        byteCount = tmp();
        out << "  " << byteCount << " = mul i64 " << n << ", " << elementSizeValue
            << "\n";
      }
      const std::string newData = tmp();
      const std::string newLen = tmp();
      const std::string r0 = tmp();
      const std::string r1 = tmp();
      out << "  " << newData << " = getelementptr inbounds i8, ptr " << data
          << ", i64 " << byteCount << "\n  " << newLen << " = sub i64 " << length
          << ", " << n << "\n  " << r0
          << " = insertvalue { ptr, i64 } zeroinitializer, ptr " << newData
          << ", 0\n  " << r1 << " = insertvalue { ptr, i64 } " << r0 << ", i64 "
          << newLen << ", 1\n  ret { ptr, i64 } " << r1 << "\n}\n\n";
      functions_ << out.str();
      return true;
    }
    return false;
  }

  std::string shimIntegerCast(std::ostringstream &out, int &next,
                              const std::string &value, const std::string &from,
                              const std::string &to) {
    if (from == to)
      return value;
    const auto width = [](const std::string &type) -> unsigned {
      if (type == "i1") return 1;
      if (type == "i8") return 8;
      if (type == "i16") return 16;
      if (type == "i32") return 32;
      if (type == "i64") return 64;
      if (type == "i128") return 128;
      return 0;
    };
    const unsigned fromWidth = width(from);
    const unsigned toWidth = width(to);
    if (fromWidth == 0 || toWidth == 0)
      return value;
    const std::string result = "%z" + std::to_string(next++);
    if (toWidth < fromWidth)
      out << "  " << result << " = trunc " << from << ' ' << value << " to "
          << to << "\n";
    else
      out << "  " << result << " = zext " << from << ' ' << value << " to "
          << to << "\n";
    return result;
  }

  std::optional<HirPrimitiveKind> primitiveKindOf(HirTypeId id) {
    id = resolveAliasType(id);
    const auto *node = module_.hir.find(id);
    if (node == nullptr)
      return std::nullopt;
    if (const auto *primitive =
            std::get_if<HirPrimitiveType>(&node->payload))
      return primitive->kind;
    return std::nullopt;
  }

  void ensureStringFormatHelpers() {
    ensureDeclaration(
        "@zeno_stage0_string_buffer_push",
        "declare i32 @zeno_stage0_string_buffer_push(ptr, ptr, i64)");
    if (emittedShimHelpers_.insert("@.zeno.fmt.push.u64").second) {
      functions_ << "define private void @.zeno.fmt.push.u64(ptr %str, i64 "
                    "%value) {\nentry:\n"
                 << "  %buf = alloca [24 x i8]\n"
                 << "  %end = getelementptr inbounds [24 x i8], ptr %buf, i32 "
                    "0, i32 24\n"
                 << "  br label %loop\n"
                 << "loop:\n"
                 << "  %pos = phi ptr [ %end, %entry ], [ %nextPos, %loop ]\n"
                 << "  %cur = phi i64 [ %value, %entry ], [ %q, %loop ]\n"
                 << "  %q = udiv i64 %cur, 10\n"
                 << "  %r = urem i64 %cur, 10\n"
                 << "  %digit = add i64 %r, 48\n"
                 << "  %d8 = trunc i64 %digit to i8\n"
                 << "  %nextPos = getelementptr inbounds i8, ptr %pos, i64 -1\n"
                 << "  store i8 %d8, ptr %nextPos\n"
                 << "  %done = icmp eq i64 %q, 0\n"
                 << "  br i1 %done, label %finish, label %loop\n"
                 << "finish:\n"
                 << "  %endI = ptrtoint ptr %end to i64\n"
                 << "  %startI = ptrtoint ptr %nextPos to i64\n"
                 << "  %len = sub i64 %endI, %startI\n"
                 << "  %push = call i32 "
                    "@zeno_stage0_string_buffer_push(ptr %str, ptr %nextPos, "
                    "i64 %len)\n"
                 << "  ret void\n}\n\n";
    }
    if (emittedShimHelpers_.insert("@.zeno.fmt.push.i64").second) {
      functions_ << "define private void @.zeno.fmt.push.i64(ptr %str, i64 "
                    "%value) {\nentry:\n"
                 << "  %neg = icmp slt i64 %value, 0\n"
                 << "  %mag = sub i64 0, %value\n"
                 << "  %chosen = select i1 %neg, i64 %mag, i64 %value\n"
                 << "  br i1 %neg, label %minus, label %digits\n"
                 << "minus:\n"
                 << "  %sign = alloca i8\n"
                 << "  store i8 45, ptr %sign\n"
                 << "  %p = call i32 @zeno_stage0_string_buffer_push(ptr %str, "
                    "ptr %sign, i64 1)\n"
                 << "  br label %digits\n"
                 << "digits:\n"
                 << "  call void @.zeno.fmt.push.u64(ptr %str, i64 %chosen)\n"
                 << "  ret void\n}\n\n";
    }
    if (emittedShimHelpers_.insert("@.zeno.fmt.push.f64").second) {
      ensureDeclaration("@snprintf",
                        "declare i32 @snprintf(ptr, i64, ptr, ...)");
      const std::string format = addStringConstant("%.15g");
      functions_ << "define private void @.zeno.fmt.push.f64(ptr %str, double "
                    "%value) {\nentry:\n"
                 << "  %buf = alloca [64 x i8]\n"
                 << "  %n = call i32 (ptr, i64, ptr, ...) @snprintf(ptr %buf, "
                    "i64 64, ptr "
                 << format << ", double %value)\n"
                 << "  %neg = icmp slt i32 %n, 0\n"
                 << "  %nz = select i1 %neg, i32 0, i32 %n\n"
                 << "  %over = icmp ugt i32 %nz, 64\n"
                 << "  %clamped = select i1 %over, i32 64, i32 %nz\n"
                 << "  %len = zext i32 %clamped to i64\n"
                 << "  %p = call i32 @zeno_stage0_string_buffer_push(ptr %str, "
                    "ptr %buf, i64 %len)\n"
                 << "  ret void\n}\n\n";
    }
  }

  bool emitStringShim(const HirFunction &function, const std::string &sym,
                      const std::string &name) {
    const std::string method = methodLeaf(name);
    const std::string layout(kStringBufferLlvm);
    const bool staticMethod =
        method == "empty" || method == "withCapacity" ||
        method == "withCapacityIn" || method == "from" || method == "fromIn";
    if (staticMethod) {
      if (!isStringBufferType(function.returnType))
        return false;
    } else {
      if (function.parameters.empty() ||
          !isStringBufferType(function.parameters[0].type))
        return false;
    }
    std::ostringstream out;
    int next = 0;
    const auto tmp = [&]() { return "%z" + std::to_string(next++); };
    out << shimDefinitionPrefix(function) << functionSignature(function, true) << " {\nentry:\n";
    if (method == "empty" || method == "withCapacity" ||
        method == "withCapacityIn") {
      ensureDeclaration(
          "@zeno_stage0_string_buffer_init_default",
          "declare i32 @zeno_stage0_string_buffer_init_default(ptr)");
      const std::string slot = tmp();
      out << "  " << slot << " = alloca " << layout << "\n"
          << "  %zinit = call i32 @zeno_stage0_string_buffer_init_default(ptr "
          << slot << ")\n";
      if (method != "empty") {
        ensureDeclaration(
            "@zeno_stage0_string_buffer_reserve",
            "declare i32 @zeno_stage0_string_buffer_reserve(ptr, i64)");
        const std::string capType = parameterLlvmType(function, 0);
        const std::string cap =
            shimI64(out, next, "%arg0", capType);
        out << "  %zres = call i32 @zeno_stage0_string_buffer_reserve(ptr "
            << slot << ", i64 " << cap << ")\n";
      }
      const std::string loaded = tmp();
      out << "  " << loaded << " = load " << layout << ", ptr " << slot
          << "\n  ret " << layout << ' ' << loaded << "\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (method == "from" || method == "fromIn") {
      if (function.parameters.empty())
        return false;
      ensureDeclaration(
          "@zeno_stage0_string_buffer_init_default",
          "declare i32 @zeno_stage0_string_buffer_init_default(ptr)");
      ensureDeclaration("@zeno_stage0_string_buffer_push",
                        "declare i32 @zeno_stage0_string_buffer_push(ptr, ptr, "
                        "i64)");
      const std::string slot = tmp();
      out << "  " << slot << " = alloca " << layout << "\n"
          << "  %zinit = call i32 @zeno_stage0_string_buffer_init_default(ptr "
          << slot << ")\n";
      const std::string textType = parameterLlvmType(function, 0);
      if (textType != "{ ptr, i64 }")
        return false;
      const std::string data = tmp();
      const std::string length = tmp();
      out << "  " << data << " = extractvalue { ptr, i64 } %arg0, 0\n"
          << "  " << length << " = extractvalue { ptr, i64 } %arg0, 1\n";
      out << "  %zpush = call i32 @zeno_stage0_string_buffer_push(ptr " << slot
          << ", ptr " << data << ", i64 " << length << ")\n";
      const std::string loaded = tmp();
      out << "  " << loaded << " = load " << layout << ", ptr " << slot
          << "\n  ret " << layout << ' ' << loaded << "\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (method == "len" || method == "isEmpty") {
      const std::string receiverType = parameterLlvmType(function, 0);
      std::string length;
      if (receiverType == layout) {
        length = tmp();
        out << "  " << length << " = extractvalue " << layout << " %arg0, 1\n";
      } else if (receiverType == "ptr") {
        const std::string slot = tmp();
        length = tmp();
        out << "  " << slot << " = getelementptr inbounds " << layout
            << ", ptr %arg0, i32 0, i32 1\n"
            << "  " << length << " = load i64, ptr " << slot << "\n";
      } else {
        return false;
      }
      if (method == "len") {
        const std::string resultType =
            llvmType(function.returnType, function.span, true);
        if (resultType == "i64") {
          out << "  ret i64 " << length << "\n}\n\n";
        } else {
          const std::string converted = tmp();
          if (resultType == "i32") {
            out << "  " << converted << " = trunc i64 " << length
                << " to i32\n";
          } else {
            out << "  " << converted << " = trunc i64 " << length << " to "
                << resultType << "\n";
          }
          out << "  ret " << resultType << ' ' << converted << "\n}\n\n";
        }
      } else {
        const std::string zero = tmp();
        out << "  " << zero << " = icmp eq i64 " << length << ", 0\n"
            << "  ret i1 " << zero << "\n}\n\n";
      }
      functions_ << out.str();
      return true;
    }
    if (method == "view" || method == "asBytes" || method == "byteView") {
      const std::string receiverType = parameterLlvmType(function, 0);
      std::string data;
      std::string length;
      if (receiverType == layout) {
        data = tmp();
        length = tmp();
        out << "  " << data << " = extractvalue " << layout << " %arg0, 0\n"
            << "  " << length << " = extractvalue " << layout << " %arg0, 1\n";
      } else if (receiverType == "ptr") {
        const std::string dp = tmp();
        const std::string lp = tmp();
        data = tmp();
        length = tmp();
        out << "  " << dp << " = getelementptr inbounds " << layout
            << ", ptr %arg0, i32 0, i32 0\n"
            << "  " << data << " = load ptr, ptr " << dp << "\n"
            << "  " << lp << " = getelementptr inbounds " << layout
            << ", ptr %arg0, i32 0, i32 1\n"
            << "  " << length << " = load i64, ptr " << lp << "\n";
      } else {
        return false;
      }
      const std::string r0 = tmp();
      const std::string r1 = tmp();
      out << "  " << r0
          << " = insertvalue { ptr, i64 } zeroinitializer, ptr " << data
          << ", 0\n"
          << "  " << r1 << " = insertvalue { ptr, i64 } " << r0 << ", i64 "
          << length << ", 1\n"
          << "  ret { ptr, i64 } " << r1 << "\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (method == "push") {
      if (function.parameters.size() != 2 ||
          parameterLlvmType(function, 0) != "ptr")
        return false;
      const std::string textType = parameterLlvmType(function, 1);
      if (textType != "{ ptr, i64 }")
        return false;
      ensureDeclaration(
          "@zeno_stage0_string_buffer_push",
          "declare i32 @zeno_stage0_string_buffer_push(ptr, ptr, i64)");
      const std::string data = tmp();
      const std::string length = tmp();
      out << "  " << data << " = extractvalue { ptr, i64 } %arg1, 0\n"
          << "  " << length << " = extractvalue { ptr, i64 } %arg1, 1\n"
          << "  %zpush = call i32 @zeno_stage0_string_buffer_push(ptr %arg0, "
             "ptr "
          << data << ", i64 " << length << ")\n"
          << "  ret void\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (method == "pushChar") {
      if (function.parameters.size() != 2 ||
          parameterLlvmType(function, 0) != "ptr")
        return false;
      ensureDeclaration(
          "@zeno_stage0_string_buffer_push",
          "declare i32 @zeno_stage0_string_buffer_push(ptr, ptr, i64)");
      const std::string paramType = parameterLlvmType(function, 1);
      std::string cp = "%arg1";
      if (paramType == "i64" || paramType == "i128") {
        cp = tmp();
        out << "  " << cp << " = trunc " << paramType << " %arg1 to i32\n";
      } else if (paramType == "i8" || paramType == "i16" || paramType == "i1") {
        cp = tmp();
        out << "  " << cp << " = zext " << paramType << " %arg1 to i32\n";
      } else if (paramType != "i32") {
        return false;
      }
      const std::string buffer = tmp();
      const std::string lt80 = tmp();
      out << "  " << buffer << " = alloca [4 x i8]\n"
          << "  " << lt80 << " = icmp ult i32 " << cp << ", 128\n"
          << "  br i1 " << lt80
          << ", label %zpc_one, label %zpc_check2\n"
          << "zpc_one:\n";
      {
        const std::string b0 = tmp();
        const std::string slot = tmp();
        out << "  " << b0 << " = trunc i32 " << cp << " to i8\n"
            << "  " << slot << " = getelementptr inbounds [4 x i8], ptr "
            << buffer << ", i32 0, i32 0\n"
            << "  store i8 " << b0 << ", ptr " << slot << "\n"
            << "  %zpc_push1 = call i32 "
               "@zeno_stage0_string_buffer_push(ptr %arg0, ptr "
            << buffer << ", i64 1)\n"
            << "  ret void\n";
      }
      const std::string lt800 = tmp();
      out << "zpc_check2:\n"
          << "  " << lt800 << " = icmp ult i32 " << cp << ", 2048\n"
          << "  br i1 " << lt800
          << ", label %zpc_two, label %zpc_check3\n"
          << "zpc_two:\n";
      {
        const std::string c0 = tmp();
        const std::string o0 = tmp();
        const std::string b0 = tmp();
        const std::string c1 = tmp();
        const std::string o1 = tmp();
        const std::string b1 = tmp();
        const std::string s0 = tmp();
        const std::string s1 = tmp();
        out << "  " << c0 << " = lshr i32 " << cp << ", 6\n"
            << "  " << o0 << " = or i32 " << c0 << ", 192\n"
            << "  " << b0 << " = trunc i32 " << o0 << " to i8\n"
            << "  " << c1 << " = and i32 " << cp << ", 63\n"
            << "  " << o1 << " = or i32 " << c1 << ", 128\n"
            << "  " << b1 << " = trunc i32 " << o1 << " to i8\n"
            << "  " << s0 << " = getelementptr inbounds [4 x i8], ptr "
            << buffer << ", i32 0, i32 0\n"
            << "  store i8 " << b0 << ", ptr " << s0 << "\n"
            << "  " << s1 << " = getelementptr inbounds [4 x i8], ptr "
            << buffer << ", i32 0, i32 1\n"
            << "  store i8 " << b1 << ", ptr " << s1 << "\n"
            << "  %zpc_push2 = call i32 "
               "@zeno_stage0_string_buffer_push(ptr %arg0, ptr "
            << buffer << ", i64 2)\n"
            << "  ret void\n";
      }
      const std::string lt10000 = tmp();
      out << "zpc_check3:\n"
          << "  " << lt10000 << " = icmp ult i32 " << cp << ", 65536\n"
          << "  br i1 " << lt10000
          << ", label %zpc_three, label %zpc_four\n"
          << "zpc_three:\n";
      {
        const std::string c0 = tmp();
        const std::string o0 = tmp();
        const std::string b0 = tmp();
        const std::string c1 = tmp();
        const std::string o1 = tmp();
        const std::string b1 = tmp();
        const std::string c2 = tmp();
        const std::string o2 = tmp();
        const std::string b2 = tmp();
        const std::string s0 = tmp();
        const std::string s1 = tmp();
        const std::string s2 = tmp();
        out << "  " << c0 << " = lshr i32 " << cp << ", 12\n"
            << "  " << o0 << " = or i32 " << c0 << ", 224\n"
            << "  " << b0 << " = trunc i32 " << o0 << " to i8\n"
            << "  " << c1 << " = lshr i32 " << cp << ", 6\n"
            << "  " << c1 << "b = and i32 " << c1 << ", 63\n"
            << "  " << o1 << " = or i32 " << c1 << "b, 128\n"
            << "  " << b1 << " = trunc i32 " << o1 << " to i8\n"
            << "  " << c2 << " = and i32 " << cp << ", 63\n"
            << "  " << o2 << " = or i32 " << c2 << ", 128\n"
            << "  " << b2 << " = trunc i32 " << o2 << " to i8\n"
            << "  " << s0 << " = getelementptr inbounds [4 x i8], ptr "
            << buffer << ", i32 0, i32 0\n"
            << "  store i8 " << b0 << ", ptr " << s0 << "\n"
            << "  " << s1 << " = getelementptr inbounds [4 x i8], ptr "
            << buffer << ", i32 0, i32 1\n"
            << "  store i8 " << b1 << ", ptr " << s1 << "\n"
            << "  " << s2 << " = getelementptr inbounds [4 x i8], ptr "
            << buffer << ", i32 0, i32 2\n"
            << "  store i8 " << b2 << ", ptr " << s2 << "\n"
            << "  %zpc_push3 = call i32 "
               "@zeno_stage0_string_buffer_push(ptr %arg0, ptr "
            << buffer << ", i64 3)\n"
            << "  ret void\n";
      }
      out << "zpc_four:\n";
      {
        const std::string c0 = tmp();
        const std::string o0 = tmp();
        const std::string b0 = tmp();
        const std::string c1 = tmp();
        const std::string m1 = tmp();
        const std::string o1 = tmp();
        const std::string b1 = tmp();
        const std::string c2 = tmp();
        const std::string m2 = tmp();
        const std::string o2 = tmp();
        const std::string b2 = tmp();
        const std::string c3 = tmp();
        const std::string o3 = tmp();
        const std::string b3 = tmp();
        const std::string s0 = tmp();
        const std::string s1 = tmp();
        const std::string s2 = tmp();
        const std::string s3 = tmp();
        out << "  " << c0 << " = lshr i32 " << cp << ", 18\n"
            << "  " << o0 << " = or i32 " << c0 << ", 240\n"
            << "  " << b0 << " = trunc i32 " << o0 << " to i8\n"
            << "  " << c1 << " = lshr i32 " << cp << ", 12\n"
            << "  " << m1 << " = and i32 " << c1 << ", 63\n"
            << "  " << o1 << " = or i32 " << m1 << ", 128\n"
            << "  " << b1 << " = trunc i32 " << o1 << " to i8\n"
            << "  " << c2 << " = lshr i32 " << cp << ", 6\n"
            << "  " << m2 << " = and i32 " << c2 << ", 63\n"
            << "  " << o2 << " = or i32 " << m2 << ", 128\n"
            << "  " << b2 << " = trunc i32 " << o2 << " to i8\n"
            << "  " << c3 << " = and i32 " << cp << ", 63\n"
            << "  " << o3 << " = or i32 " << c3 << ", 128\n"
            << "  " << b3 << " = trunc i32 " << o3 << " to i8\n"
            << "  " << s0 << " = getelementptr inbounds [4 x i8], ptr "
            << buffer << ", i32 0, i32 0\n"
            << "  store i8 " << b0 << ", ptr " << s0 << "\n"
            << "  " << s1 << " = getelementptr inbounds [4 x i8], ptr "
            << buffer << ", i32 0, i32 1\n"
            << "  store i8 " << b1 << ", ptr " << s1 << "\n"
            << "  " << s2 << " = getelementptr inbounds [4 x i8], ptr "
            << buffer << ", i32 0, i32 2\n"
            << "  store i8 " << b2 << ", ptr " << s2 << "\n"
            << "  " << s3 << " = getelementptr inbounds [4 x i8], ptr "
            << buffer << ", i32 0, i32 3\n"
            << "  store i8 " << b3 << ", ptr " << s3 << "\n"
            << "  %zpc_push4 = call i32 "
               "@zeno_stage0_string_buffer_push(ptr %arg0, ptr "
            << buffer << ", i64 4)\n"
            << "  ret void\n}\n\n";
      }
      functions_ << out.str();
      return true;
    }
    if (method == "pushFormat") {
      if (function.parameters.size() != 2 ||
          parameterLlvmType(function, 0) != "ptr")
        return false;
      const HirTypeId valueType = function.parameters[1].type;
      const std::string valueLlvm = parameterLlvmType(function, 1);
      const auto kind = primitiveKindOf(valueType);
      const bool stringValue = isStringBufferType(valueType);
      const bool textValue = !stringValue && (isSliceLikeType(valueType, function.span) ||
                                             (kind && *kind == HirPrimitiveKind::String));
      ensureDeclaration(
          "@zeno_stage0_string_buffer_push",
          "declare i32 @zeno_stage0_string_buffer_push(ptr, ptr, i64)");
      if (stringValue) {
        if (valueLlvm != layout)
          return false;
        const std::string data = tmp();
        const std::string length = tmp();
        out << "  " << data << " = extractvalue " << layout << " %arg1, 0\n"
            << "  " << length << " = extractvalue " << layout << " %arg1, 1\n"
            << "  %zfmt_push = call i32 "
               "@zeno_stage0_string_buffer_push(ptr %arg0, ptr "
            << data << ", i64 " << length << ")\n"
            << "  ret void\n}\n\n";
      } else if (textValue) {
        if (valueLlvm != "{ ptr, i64 }")
          return false;
        const std::string data = tmp();
        const std::string length = tmp();
        out << "  " << data << " = extractvalue { ptr, i64 } %arg1, 0\n"
            << "  " << length << " = extractvalue { ptr, i64 } %arg1, 1\n"
            << "  %zfmt_push = call i32 "
               "@zeno_stage0_string_buffer_push(ptr %arg0, ptr "
            << data << ", i64 " << length << ")\n"
            << "  ret void\n}\n\n";
      } else if (kind && *kind == HirPrimitiveKind::Bool) {
        const std::string trueConst = addStringConstant("true");
        const std::string falseConst = addStringConstant("false");
        out << "  br i1 %arg1, label %zfmt_true, label %zfmt_false\n"
            << "zfmt_true:\n"
            << "  %zfmt_pt = call i32 "
               "@zeno_stage0_string_buffer_push(ptr %arg0, ptr "
            << trueConst << ", i64 4)\n"
            << "  ret void\n"
            << "zfmt_false:\n"
            << "  %zfmt_pf = call i32 "
               "@zeno_stage0_string_buffer_push(ptr %arg0, ptr "
            << falseConst << ", i64 5)\n"
            << "  ret void\n}\n\n";
      } else if (kind && (*kind == HirPrimitiveKind::F64 ||
                          *kind == HirPrimitiveKind::F32)) {
        ensureStringFormatHelpers();
        if (*kind == HirPrimitiveKind::F32) {
          const std::string wide = tmp();
          out << "  " << wide << " = fpext float %arg1 to double\n"
              << "  call void @.zeno.fmt.push.f64(ptr %arg0, double " << wide
              << ")\n  ret void\n}\n\n";
        } else {
          out << "  call void @.zeno.fmt.push.f64(ptr %arg0, double %arg1)\n"
              << "  ret void\n}\n\n";
        }
      } else if (kind && (*kind == HirPrimitiveKind::I8 ||
                          *kind == HirPrimitiveKind::I16 ||
                          *kind == HirPrimitiveKind::I32 ||
                          *kind == HirPrimitiveKind::I64 ||
                          *kind == HirPrimitiveKind::I128 ||
                          *kind == HirPrimitiveKind::U8 ||
                          *kind == HirPrimitiveKind::U16 ||
                          *kind == HirPrimitiveKind::U32 ||
                          *kind == HirPrimitiveKind::U64 ||
                          *kind == HirPrimitiveKind::U128 ||
                          *kind == HirPrimitiveKind::Char)) {
        ensureStringFormatHelpers();
        const bool isSigned =
            *kind == HirPrimitiveKind::I8 || *kind == HirPrimitiveKind::I16 ||
            *kind == HirPrimitiveKind::I32 || *kind == HirPrimitiveKind::I64 ||
            *kind == HirPrimitiveKind::I128;
        std::string value = "%arg1";
        if (valueLlvm == "i1") {
          value = tmp();
          out << "  " << value << " = zext i1 %arg1 to i64\n";
        } else if (valueLlvm == "i8" || valueLlvm == "i16" ||
                   valueLlvm == "i32") {
          value = tmp();
          out << "  " << value << " = "
              << (isSigned ? "sext " : "zext ") << valueLlvm
              << " %arg1 to i64\n";
        } else if (valueLlvm == "i128") {
          value = tmp();
          out << "  " << value << " = trunc i128 %arg1 to i64\n";
        } else if (valueLlvm != "i64") {
          return false;
        }
        out << "  call void @" << (isSigned ? ".zeno.fmt.push.i64"
                                           : ".zeno.fmt.push.u64")
            << "(ptr %arg0, i64 " << value << ")\n"
            << "  ret void\n}\n\n";
      } else {
        return false;
      }
      functions_ << out.str();
      return true;
    }
    if (method == "clear") {
      if (parameterLlvmType(function, 0) != "ptr")
        return false;
      const std::string lp = tmp();
      out << "  " << lp << " = getelementptr inbounds " << layout
          << ", ptr %arg0, i32 0, i32 1\n"
          << "  store i64 0, ptr " << lp << "\n  ret void\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (method == "reserve") {
      if (function.parameters.size() != 2 ||
          parameterLlvmType(function, 0) != "ptr")
        return false;
      ensureDeclaration(
          "@zeno_stage0_string_buffer_reserve",
          "declare i32 @zeno_stage0_string_buffer_reserve(ptr, i64)");
      const std::string cap =
          shimI64(out, next, "%arg1", parameterLlvmType(function, 1));
      out << "  %zres = call i32 @zeno_stage0_string_buffer_reserve(ptr %arg0, "
             "i64 "
          << cap << ")\n  ret void\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (method == "drop") {
      ensureDeclaration("@zeno_stage0_string_buffer_drop",
                        "declare void @zeno_stage0_string_buffer_drop(ptr)");
      const std::string receiverType = parameterLlvmType(function, 0);
      if (receiverType == "ptr") {
        out << "  call void @zeno_stage0_string_buffer_drop(ptr %arg0)\n"
            << "  ret void\n}\n\n";
      } else if (receiverType == layout) {
        const std::string slot = tmp();
        out << "  " << slot << " = alloca " << layout << "\n"
            << "  store " << layout << " %arg0, ptr " << slot << "\n"
            << "  call void @zeno_stage0_string_buffer_drop(ptr " << slot
            << ")\n  ret void\n}\n\n";
      } else {
        return false;
      }
      functions_ << out.str();
      return true;
    }
    return false;
  }

  bool emitVectorShim(const HirFunction &function, const std::string &sym,
                      const std::string &name) {
    const std::string method = methodLeaf(name);
    const std::string layout(kVectorLlvm);
    const bool staticMethod =
        method == "empty" || method == "withCapacity" ||
        method == "withCapacityIn";
    HirTypeId receiverTypeId;
    if (staticMethod) {
      if (!isVectorType(function.returnType))
        return false;
      receiverTypeId = function.returnType;
    } else {
      if (function.parameters.empty() ||
          !isVectorType(function.parameters[0].type))
        return false;
      receiverTypeId = function.parameters[0].type;
    }
    const auto typeArgs = namedTypeArguments(receiverTypeId);
    const HirTypeId elementType = typeArgs.empty() ? HirTypeId{} : typeArgs[0];
    if (!elementType.valid())
      return false;
    const std::string elementLlvm = llvmType(elementType, function.span);
    const std::string elementAlignValue = llvmAlignOfExpr(elementLlvm);
    const std::string elementSizeValue = llvmSizeOfExpr(elementLlvm);
    std::ostringstream out;
    int next = 0;
    const auto tmp = [&]() { return "%z" + std::to_string(next++); };
    out << shimDefinitionPrefix(function) << functionSignature(function, true) << " {\nentry:\n";
    if (method == "empty" || method == "withCapacity" ||
        method == "withCapacityIn") {
      ensureDeclaration(
          "@zeno_stage0_vector_init_default",
          "declare i32 @zeno_stage0_vector_init_default(ptr, i64, i64)");
      const std::string slot = tmp();
      out << "  " << slot << " = alloca " << layout << "\n"
          << "  %zinit = call i32 @zeno_stage0_vector_init_default(ptr " << slot
          << ", i64 " << elementSizeValue << ", i64 " << elementAlignValue
          << ")\n";
      if (method != "empty") {
        ensureDeclaration("@zeno_stage0_vector_reserve",
                          "declare i32 @zeno_stage0_vector_reserve(ptr, i64)");
        const std::string cap =
            shimI64(out, next, "%arg0", parameterLlvmType(function, 0));
        out << "  %zres = call i32 @zeno_stage0_vector_reserve(ptr " << slot
            << ", i64 " << cap << ")\n";
      }
      const std::string loaded = tmp();
      out << "  " << loaded << " = load " << layout << ", ptr " << slot
          << "\n  ret " << layout << ' ' << loaded << "\n}\n\n";
      functions_ << out.str();
      return true;
    }
    const std::string receiverType = parameterLlvmType(function, 0);
    if (method == "len" || method == "capacity" || method == "isEmpty") {
      std::string length;
      const unsigned index = method == "capacity" ? 2 : 1;
      if (receiverType == layout) {
        length = tmp();
        out << "  " << length << " = extractvalue " << layout
            << " %arg0, " << index << "\n";
      } else if (receiverType == "ptr") {
        const std::string slot = tmp();
        length = tmp();
        out << "  " << slot << " = getelementptr inbounds " << layout
            << ", ptr %arg0, i32 0, i32 " << index << "\n"
            << "  " << length << " = load i64, ptr " << slot << "\n";
      } else {
        return false;
      }
      if (method == "isEmpty") {
        const std::string isZero = tmp();
        out << "  " << isZero << " = icmp eq i64 " << length << ", 0\n"
            << "  ret i1 " << isZero << "\n}\n\n";
      } else {
        const std::string resultType =
            llvmType(function.returnType, function.span, true);
        std::string result = length;
        if (resultType != "i64") {
          result = tmp();
          if (resultType == "i32")
            out << "  " << result << " = trunc i64 " << length << " to i32\n";
          else
            out << "  " << result << " = trunc i64 " << length << " to "
                << resultType << "\n";
        }
        out << "  ret " << resultType << ' ' << result << "\n}\n\n";
      }
      functions_ << out.str();
      return true;
    }
    if (method == "push") {
      if (function.parameters.size() != 2 || receiverType != "ptr")
        return false;
      ensureDeclaration("@zeno_stage0_vector_push",
                        "declare i32 @zeno_stage0_vector_push(ptr, ptr)");
      const std::string valueType = parameterLlvmType(function, 1);
      const std::string spill = tmp();
      out << "  " << spill << " = alloca " << valueType << "\n"
          << "  store " << valueType << " %arg1, ptr " << spill << "\n"
          << "  %zpush = call i32 @zeno_stage0_vector_push(ptr %arg0, ptr "
          << spill << ")\n  ret void\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (method == "pop") {
      if (receiverType != "ptr")
        return false;
      const auto tagged = taggedEnumKind(function.returnType);
      if (tagged != TaggedEnumKind::Option)
        return false;
      const auto payloads =
          taggedPayloadTypes(function.returnType, TaggedEnumKind::Option);
      const HirTypeId payload = payloads.first ? *payloads.first : elementType;
      const std::string payloadLlvm = llvmType(payload, function.span);
      const std::string optionLlvm =
          llvmType(function.returnType, function.span);
      const std::string lenPtr = tmp();
      const std::string len = tmp();
      const std::string isEmpty = tmp();
      out << "  " << lenPtr << " = getelementptr inbounds " << layout
          << ", ptr %arg0, i32 0, i32 1\n"
          << "  " << len << " = load i64, ptr " << lenPtr << "\n"
          << "  " << isEmpty << " = icmp eq i64 " << len << ", 0\n"
          << "  br i1 " << isEmpty << ", label %zpop_none, label %zpop_some\n"
          << "zpop_none:\n"
          << "  ret " << optionLlvm << " zeroinitializer\n"
          << "zpop_some:\n";
      const std::string newLen = tmp();
      const std::string dataPtr = tmp();
      const std::string data = tmp();
      const std::string elementPtr = tmp();
      const std::string element = tmp();
      const std::string some0 = tmp();
      const std::string some1 = tmp();
      out << "  " << newLen << " = sub i64 " << len << ", 1\n"
          << "  store i64 " << newLen << ", ptr " << lenPtr << "\n"
          << "  " << dataPtr << " = getelementptr inbounds " << layout
          << ", ptr %arg0, i32 0, i32 0\n"
          << "  " << data << " = load ptr, ptr " << dataPtr << "\n"
          << "  " << elementPtr << " = getelementptr inbounds " << payloadLlvm
          << ", ptr " << data << ", i64 " << newLen << "\n"
          << "  " << element << " = load " << payloadLlvm << ", ptr "
          << elementPtr << "\n"
          << "  " << some0 << " = insertvalue " << optionLlvm
          << " zeroinitializer, i1 true, 0\n"
          << "  " << some1 << " = insertvalue " << optionLlvm << ' ' << some0
          << ", " << payloadLlvm << ' ' << element << ", 1\n"
          << "  ret " << optionLlvm << ' ' << some1 << "\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (method == "get" || method == "at" || method == "atMut") {
      if (function.parameters.size() < 2)
        return false;
      const bool mut = method == "atMut";
      if (mut && receiverType != "ptr")
        return false;
      std::string data;
      std::string length;
      if (receiverType == "ptr") {
        const std::string dp = tmp();
        const std::string lp = tmp();
        data = tmp();
        length = tmp();
        out << "  " << dp << " = getelementptr inbounds " << layout
            << ", ptr %arg0, i32 0, i32 0\n"
            << "  " << data << " = load ptr, ptr " << dp << "\n"
            << "  " << lp << " = getelementptr inbounds " << layout
            << ", ptr %arg0, i32 0, i32 1\n"
            << "  " << length << " = load i64, ptr " << lp << "\n";
      } else if (receiverType == layout) {
        data = tmp();
        length = tmp();
        out << "  " << data << " = extractvalue " << layout << " %arg0, 0\n"
            << "  " << length << " = extractvalue " << layout << " %arg0, 1\n";
      } else {
        return false;
      }
      const std::string index =
          shimI64(out, next, "%arg1", parameterLlvmType(function, 1));
      if (method == "get") {
        const auto tagged = taggedEnumKind(function.returnType);
        if (tagged != TaggedEnumKind::Option)
          return false;
        const auto payloads =
          taggedPayloadTypes(function.returnType, TaggedEnumKind::Option);
        const HirTypeId payload =
            payloads.first ? *payloads.first : elementType;
        const std::string payloadLlvm = llvmType(payload, function.span);
        const std::string optionLlvm =
            llvmType(function.returnType, function.span);
        const std::string inBounds = tmp();
        const std::string elementPtr = tmp();
        const std::string element = tmp();
        const std::string some0 = tmp();
        const std::string some1 = tmp();
        // Reuse safe control flow: compare before dereferencing.
        out << "  " << inBounds << " = icmp ult i64 " << index << ", " << length
            << "\n  br i1 " << inBounds
            << ", label %zget_some, label %zget_none\n"
            << "zget_some:\n"
            << "  " << elementPtr << " = getelementptr inbounds " << payloadLlvm
            << ", ptr " << data << ", i64 " << index << "\n"
            << "  " << element << " = load " << payloadLlvm << ", ptr "
            << elementPtr << "\n"
            << "  " << some0 << " = insertvalue " << optionLlvm
            << " zeroinitializer, i1 true, 0\n"
            << "  " << some1 << " = insertvalue " << optionLlvm << ' ' << some0
            << ", " << payloadLlvm << ' ' << element << ", 1\n"
            << "  ret " << optionLlvm << ' ' << some1 << "\n"
            << "zget_none:\n"
            << "  ret " << optionLlvm << " zeroinitializer\n}\n\n";
      } else {
        const bool borrow = function.returnMode != HirReturnMode::Owned;
        const std::string elementPtr = tmp();
        out << "  " << elementPtr << " = getelementptr inbounds " << elementLlvm
            << ", ptr " << data << ", i64 " << index << "\n";
        if (borrow) {
          out << "  ret ptr " << elementPtr << "\n}\n\n";
        } else {
          const std::string resultType =
              llvmType(function.returnType, function.span, true);
          const std::string loaded = tmp();
          out << "  " << loaded << " = load " << resultType << ", ptr "
              << elementPtr << "\n  ret " << resultType << ' ' << loaded
              << "\n}\n\n";
        }
      }
      functions_ << out.str();
      return true;
    }
    if (method == "view" || method == "viewMut" || method == "asSlice") {
      std::string data;
      std::string length;
      if (receiverType == "ptr") {
        const std::string dp = tmp();
        const std::string lp = tmp();
        data = tmp();
        length = tmp();
        out << "  " << dp << " = getelementptr inbounds " << layout
            << ", ptr %arg0, i32 0, i32 0\n"
            << "  " << data << " = load ptr, ptr " << dp << "\n"
            << "  " << lp << " = getelementptr inbounds " << layout
            << ", ptr %arg0, i32 0, i32 1\n"
            << "  " << length << " = load i64, ptr " << lp << "\n";
      } else if (receiverType == layout) {
        data = tmp();
        length = tmp();
        out << "  " << data << " = extractvalue " << layout << " %arg0, 0\n"
            << "  " << length << " = extractvalue " << layout << " %arg0, 1\n";
      } else {
        return false;
      }
      const std::string r0 = tmp();
      const std::string r1 = tmp();
      out << "  " << r0
          << " = insertvalue { ptr, i64 } zeroinitializer, ptr " << data
          << ", 0\n"
          << "  " << r1 << " = insertvalue { ptr, i64 } " << r0 << ", i64 "
          << length << ", 1\n"
          << "  ret { ptr, i64 } " << r1 << "\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (method == "clear") {
      if (receiverType != "ptr")
        return false;
      const std::string lp = tmp();
      out << "  " << lp << " = getelementptr inbounds " << layout
          << ", ptr %arg0, i32 0, i32 1\n"
          << "  store i64 0, ptr " << lp << "\n  ret void\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (method == "append") {
      if (function.parameters.size() != 2 || receiverType != "ptr")
        return false;
      if (parameterLlvmType(function, 1) != layout)
        return false;
      ensureDeclaration("@zeno_stage0_vector_reserve",
                        "declare i32 @zeno_stage0_vector_reserve(ptr, i64)");
      ensureDeclaration("@zeno_stage0_vector_drop",
                        "declare void @zeno_stage0_vector_drop(ptr)");
      ensureDeclaration(
          "@llvm.memcpy.p0.p0.i64",
          "declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1 immarg)");
      const std::string otherSlot = tmp();
      const std::string selfLenPtr = tmp();
      const std::string selfLen = tmp();
      const std::string otherData = tmp();
      const std::string otherLen = tmp();
      const std::string newLen = tmp();
      out << "  " << otherSlot << " = alloca " << layout << "\n  store "
          << layout << " %arg1, ptr " << otherSlot << "\n  " << selfLenPtr
          << " = getelementptr inbounds " << layout
          << ", ptr %arg0, i32 0, i32 1\n"
          << "  " << selfLen << " = load i64, ptr " << selfLenPtr << "\n"
          << "  " << otherData << " = extractvalue " << layout
          << " %arg1, 0\n"
          << "  " << otherLen << " = extractvalue " << layout
          << " %arg1, 1\n"
          << "  " << newLen << " = add i64 " << selfLen << ", " << otherLen
          << "\n"
          << "  %zap_res = call i32 @zeno_stage0_vector_reserve(ptr %arg0, "
             "i64 "
          << newLen << ")\n"
          << "  %zap_has = icmp ugt i64 " << otherLen << ", 0\n"
          << "  br i1 %zap_has, label %zap_copy, label %zap_done\n"
          << "zap_copy:\n";
      const std::string selfDataPtr = tmp();
      const std::string selfData = tmp();
      const std::string selfOff = tmp();
      const std::string dest = tmp();
      const std::string bytes = tmp();
      out << "  " << selfDataPtr << " = getelementptr inbounds " << layout
          << ", ptr %arg0, i32 0, i32 0\n"
          << "  " << selfData << " = load ptr, ptr " << selfDataPtr << "\n"
          << "  " << selfOff << " = mul i64 " << selfLen << ", "
          << elementSizeValue << "\n"
          << "  " << dest << " = getelementptr inbounds i8, ptr " << selfData
          << ", i64 " << selfOff << "\n"
          << "  " << bytes << " = mul i64 " << otherLen << ", "
          << elementSizeValue << "\n"
          << "  call void @llvm.memcpy.p0.p0.i64(ptr " << dest << ", ptr "
          << otherData << ", i64 " << bytes << ", i1 false)\n"
          << "  br label %zap_done\n"
          << "zap_done:\n"
          << "  store i64 " << newLen << ", ptr " << selfLenPtr
          << "\n  call void @zeno_stage0_vector_drop(ptr " << otherSlot
          << ")\n  ret void\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (method == "removeAt") {
      if (function.parameters.size() != 2 || receiverType != "ptr")
        return false;
      ensureDeclaration("@llvm.trap", "declare void @llvm.trap()");
      ensureDeclaration(
          "@llvm.memmove.p0.p0.i64",
          "declare void @llvm.memmove.p0.p0.i64(ptr, ptr, i64, i1 immarg)");
      const std::string lenPtr = tmp();
      const std::string len = tmp();
      const std::string index =
          shimI64(out, next, "%arg1", parameterLlvmType(function, 1));
      const std::string inBounds = tmp();
      out << "  " << lenPtr << " = getelementptr inbounds " << layout
          << ", ptr %arg0, i32 0, i32 1\n"
          << "  " << len << " = load i64, ptr " << lenPtr << "\n"
          << "  " << inBounds << " = icmp ult i64 " << index << ", " << len
          << "\n  br i1 " << inBounds
          << ", label %zrem_ok, label %zrem_trap\n"
          << "zrem_trap:\n  call void @llvm.trap()\n  unreachable\n"
          << "zrem_ok:\n";
      const std::string dataPtr = tmp();
      const std::string data = tmp();
      const std::string offset = tmp();
      const std::string elemPtr = tmp();
      out << "  " << dataPtr << " = getelementptr inbounds " << layout
          << ", ptr %arg0, i32 0, i32 0\n"
          << "  " << data << " = load ptr, ptr " << dataPtr << "\n"
          << "  " << offset << " = mul i64 " << index << ", "
          << elementSizeValue << "\n"
          << "  " << elemPtr << " = getelementptr inbounds i8, ptr " << data
          << ", i64 " << offset << "\n";
      const std::string resultType =
          llvmType(function.returnType, function.span, true);
      std::string oldValue;
      if (resultType != "void") {
        oldValue = tmp();
        out << "  " << oldValue << " = load " << resultType << ", ptr "
            << elemPtr << "\n";
      }
      const std::string remaining = tmp();
      const std::string shiftCount = tmp();
      const std::string shiftBytes = tmp();
      const std::string srcPtr = tmp();
      const std::string hasShift = tmp();
      out << "  " << remaining << " = sub i64 " << len << ", " << index
          << "\n"
          << "  " << shiftCount << " = sub i64 " << remaining << ", 1\n"
          << "  " << shiftBytes << " = mul i64 " << shiftCount << ", "
          << elementSizeValue << "\n"
          << "  " << srcPtr << " = getelementptr inbounds i8, ptr " << elemPtr
          << ", i64 " << elementSizeValue << "\n"
          << "  " << hasShift << " = icmp ugt i64 " << shiftCount
          << ", 0\n  br i1 " << hasShift
          << ", label %zrem_shift, label %zrem_after\n"
          << "zrem_shift:\n"
          << "  call void @llvm.memmove.p0.p0.i64(ptr " << elemPtr
          << ", ptr " << srcPtr << ", i64 " << shiftBytes << ", i1 false)\n"
          << "  br label %zrem_after\n"
          << "zrem_after:\n";
      const std::string newLen = tmp();
      out << "  " << newLen << " = sub i64 " << len << ", 1\n"
          << "  store i64 " << newLen << ", ptr " << lenPtr << "\n";
      if (resultType == "void") {
        out << "  ret void\n}\n\n";
      } else {
        out << "  ret " << resultType << ' ' << oldValue << "\n}\n\n";
      }
      functions_ << out.str();
      return true;
    }
    if (method == "replaceAt") {
      if (function.parameters.size() != 3 || receiverType != "ptr")
        return false;
      ensureDeclaration("@llvm.trap", "declare void @llvm.trap()");
      const std::string lenPtr = tmp();
      const std::string len = tmp();
      const std::string index =
          shimI64(out, next, "%arg1", parameterLlvmType(function, 1));
      const std::string inBounds = tmp();
      out << "  " << lenPtr << " = getelementptr inbounds " << layout
          << ", ptr %arg0, i32 0, i32 1\n"
          << "  " << len << " = load i64, ptr " << lenPtr << "\n"
          << "  " << inBounds << " = icmp ult i64 " << index << ", " << len
          << "\n  br i1 " << inBounds
          << ", label %zrep_ok, label %zrep_trap\n"
          << "zrep_trap:\n  call void @llvm.trap()\n  unreachable\n"
          << "zrep_ok:\n";
      const std::string dataPtr = tmp();
      const std::string data = tmp();
      const std::string offset = tmp();
      const std::string elemPtr = tmp();
      const std::string valueType = parameterLlvmType(function, 2);
      out << "  " << dataPtr << " = getelementptr inbounds " << layout
          << ", ptr %arg0, i32 0, i32 0\n"
          << "  " << data << " = load ptr, ptr " << dataPtr << "\n"
          << "  " << offset << " = mul i64 " << index << ", "
          << elementSizeValue << "\n"
          << "  " << elemPtr << " = getelementptr inbounds i8, ptr " << data
          << ", i64 " << offset << "\n";
      const std::string resultType =
          llvmType(function.returnType, function.span, true);
      std::string oldValue;
      if (resultType != "void") {
        oldValue = tmp();
        out << "  " << oldValue << " = load " << resultType << ", ptr "
            << elemPtr << "\n";
      }
      out << "  store " << valueType << " %arg2, ptr " << elemPtr << "\n";
      if (resultType == "void") {
        out << "  ret void\n}\n\n";
      } else {
        out << "  ret " << resultType << ' ' << oldValue << "\n}\n\n";
      }
      functions_ << out.str();
      return true;
    }
    if (method == "swap") {
      if (function.parameters.size() != 3 || receiverType != "ptr")
        return false;
      ensureDeclaration("@llvm.trap", "declare void @llvm.trap()");
      ensureDeclaration(
          "@llvm.memcpy.p0.p0.i64",
          "declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1 immarg)");
      const std::string lenPtr = tmp();
      const std::string len = tmp();
      const std::string first =
          shimI64(out, next, "%arg1", parameterLlvmType(function, 1));
      const std::string second =
          shimI64(out, next, "%arg2", parameterLlvmType(function, 2));
      const std::string inFirst = tmp();
      const std::string inSecond = tmp();
      const std::string inBoth = tmp();
      const std::string same = tmp();
      out << "  " << lenPtr << " = getelementptr inbounds " << layout
          << ", ptr %arg0, i32 0, i32 1\n"
          << "  " << len << " = load i64, ptr " << lenPtr << "\n"
          << "  " << inFirst << " = icmp ult i64 " << first << ", " << len
          << "\n"
          << "  " << inSecond << " = icmp ult i64 " << second << ", " << len
          << "\n"
          << "  " << inBoth << " = and i1 " << inFirst << ", " << inSecond
          << "\n  br i1 " << inBoth
          << ", label %zswap_ok, label %zswap_trap\n"
          << "zswap_trap:\n  call void @llvm.trap()\n  unreachable\n"
          << "zswap_ok:\n"
          << "  " << same << " = icmp eq i64 " << first << ", " << second
          << "\n  br i1 " << same
          << ", label %zswap_done, label %zswap_do\n"
          << "zswap_do:\n";
      const std::string dataPtr = tmp();
      const std::string data = tmp();
      const std::string off1 = tmp();
      const std::string off2 = tmp();
      const std::string slot1 = tmp();
      const std::string slot2 = tmp();
      const std::string temp = tmp();
      out << "  " << dataPtr << " = getelementptr inbounds " << layout
          << ", ptr %arg0, i32 0, i32 0\n"
          << "  " << data << " = load ptr, ptr " << dataPtr << "\n"
          << "  " << off1 << " = mul i64 " << first << ", " << elementSizeValue
          << "\n"
          << "  " << off2 << " = mul i64 " << second << ", "
          << elementSizeValue << "\n"
          << "  " << slot1 << " = getelementptr inbounds i8, ptr " << data
          << ", i64 " << off1 << "\n"
          << "  " << slot2 << " = getelementptr inbounds i8, ptr " << data
          << ", i64 " << off2 << "\n"
          << "  " << temp << " = alloca " << elementLlvm << "\n"
          << "  call void @llvm.memcpy.p0.p0.i64(ptr " << temp << ", ptr "
          << slot1 << ", i64 " << elementSizeValue << ", i1 false)\n"
          << "  call void @llvm.memcpy.p0.p0.i64(ptr " << slot1 << ", ptr "
          << slot2 << ", i64 " << elementSizeValue << ", i1 false)\n"
          << "  call void @llvm.memcpy.p0.p0.i64(ptr " << slot2 << ", ptr "
          << temp << ", i64 " << elementSizeValue << ", i1 false)\n"
          << "  br label %zswap_done\n"
          << "zswap_done:\n  ret void\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (method == "truncate") {
      if (function.parameters.size() != 2 || receiverType != "ptr")
        return false;
      const std::string lenPtr = tmp();
      const std::string len = tmp();
      const std::string newLen =
          shimI64(out, next, "%arg1", parameterLlvmType(function, 1));
      const std::string smaller = tmp();
      const std::string chosen = tmp();
      out << "  " << lenPtr << " = getelementptr inbounds " << layout
          << ", ptr %arg0, i32 0, i32 1\n"
          << "  " << len << " = load i64, ptr " << lenPtr << "\n"
          << "  " << smaller << " = icmp ult i64 " << newLen << ", " << len
          << "\n"
          << "  " << chosen << " = select i1 " << smaller << ", i64 " << newLen
          << ", i64 " << len << "\n"
          << "  store i64 " << chosen << ", ptr " << lenPtr
          << "\n  ret void\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (method == "reserve" || method == "tryReserve") {
      if (function.parameters.size() != 2 || receiverType != "ptr")
        return false;
      ensureDeclaration("@zeno_stage0_vector_reserve",
                        "declare i32 @zeno_stage0_vector_reserve(ptr, i64)");
      const std::string cap =
          shimI64(out, next, "%arg1", parameterLlvmType(function, 1));
      out << "  %zres = call i32 @zeno_stage0_vector_reserve(ptr %arg0, i64 "
          << cap << ")\n";
      const std::string resultType =
          llvmType(function.returnType, function.span, true);
      if (resultType == "void") {
        out << "  ret void\n}\n\n";
      } else {
        out << "  ret " << resultType << " zeroinitializer\n}\n\n";
      }
      functions_ << out.str();
      return true;
    }
    if (method == "drop") {
      ensureDeclaration("@zeno_stage0_vector_drop",
                        "declare void @zeno_stage0_vector_drop(ptr)");
      if (receiverType == "ptr") {
        out << "  call void @zeno_stage0_vector_drop(ptr %arg0)\n"
            << "  ret void\n}\n\n";
      } else if (receiverType == layout) {
        const std::string slot = tmp();
        out << "  " << slot << " = alloca " << layout << "\n"
            << "  store " << layout << " %arg0, ptr " << slot << "\n"
            << "  call void @zeno_stage0_vector_drop(ptr " << slot
            << ")\n  ret void\n}\n\n";
      } else {
        return false;
      }
      functions_ << out.str();
      return true;
    }
    return false;
  }

  std::pair<std::string, std::string> ensureMapCallbacks(bool textKey) {
    const std::string hashName =
        textKey ? "@.zeno.map.hash.text" : "@.zeno.map.hash.bytes";
    const std::string equalName =
        textKey ? "@.zeno.map.equal.text" : "@.zeno.map.equal.bytes";
    if (emittedShimHelpers_.insert(hashName).second) {
      std::ostringstream out;
      if (textKey) {
        out << "define private i64 " << hashName
            << "(ptr %ctx, ptr %key, i64 %size) {\nentry:\n"
            << "  %data = load ptr, ptr %key\n"
            << "  %lenPtr = getelementptr inbounds i8, ptr %key, i64 8\n"
            << "  %len = load i64, ptr %lenPtr\n"
            << "  br label %loop\n"
            << "loop:\n"
            << "  %i = phi i64 [ 0, %entry ], [ %next, %body ]\n"
            << "  %h = phi i64 [ 1469598103934665603, %entry ], [ %h2, %body "
               "]\n"
            << "  %done = icmp uge i64 %i, %len\n"
            << "  br i1 %done, label %exit, label %body\n"
            << "body:\n"
            << "  %p = getelementptr inbounds i8, ptr %data, i64 %i\n"
            << "  %b = load i8, ptr %p\n"
            << "  %b64 = zext i8 %b to i64\n"
            << "  %x = xor i64 %h, %b64\n"
            << "  %h2 = mul i64 %x, 1099511628211\n"
            << "  %next = add i64 %i, 1\n"
            << "  br label %loop\n"
            << "exit:\n"
            << "  ret i64 %h\n}\n\n";
      } else {
        out << "define private i64 " << hashName
            << "(ptr %ctx, ptr %key, i64 %size) {\nentry:\n"
            << "  br label %loop\n"
            << "loop:\n"
            << "  %i = phi i64 [ 0, %entry ], [ %next, %body ]\n"
            << "  %h = phi i64 [ 1469598103934665603, %entry ], [ %h2, %body "
               "]\n"
            << "  %done = icmp uge i64 %i, %size\n"
            << "  br i1 %done, label %exit, label %body\n"
            << "body:\n"
            << "  %p = getelementptr inbounds i8, ptr %key, i64 %i\n"
            << "  %b = load i8, ptr %p\n"
            << "  %b64 = zext i8 %b to i64\n"
            << "  %x = xor i64 %h, %b64\n"
            << "  %h2 = mul i64 %x, 1099511628211\n"
            << "  %next = add i64 %i, 1\n"
            << "  br label %loop\n"
            << "exit:\n"
            << "  ret i64 %h\n}\n\n";
      }
      functions_ << out.str();
    }
    if (emittedShimHelpers_.insert(equalName).second) {
      ensureDeclaration("@memcmp", "declare i32 @memcmp(ptr, ptr, i64)");
      std::ostringstream out;
      if (textKey) {
        out << "define private i32 " << equalName
            << "(ptr %ctx, ptr %a, ptr %b, i64 %size) {\nentry:\n"
            << "  %ad = load ptr, ptr %a\n"
            << "  %alPtr = getelementptr inbounds i8, ptr %a, i64 8\n"
            << "  %al = load i64, ptr %alPtr\n"
            << "  %bd = load ptr, ptr %b\n"
            << "  %blPtr = getelementptr inbounds i8, ptr %b, i64 8\n"
            << "  %bl = load i64, ptr %blPtr\n"
            << "  %lenEq = icmp eq i64 %al, %bl\n"
            << "  br i1 %lenEq, label %check_zero, label %false\n"
            << "check_zero:\n"
            << "  %isZero = icmp eq i64 %al, 0\n"
            << "  br i1 %isZero, label %true, label %cmp\n"
            << "true:\n"
            << "  ret i32 1\n"
            << "cmp:\n"
            << "  %c = call i32 @memcmp(ptr %ad, ptr %bd, i64 %al)\n"
            << "  %eq = icmp eq i32 %c, 0\n"
            << "  %r = zext i1 %eq to i32\n"
            << "  ret i32 %r\n"
            << "false:\n"
            << "  ret i32 0\n}\n\n";
      } else {
        out << "define private i32 " << equalName
            << "(ptr %ctx, ptr %a, ptr %b, i64 %size) {\nentry:\n"
            << "  %c = call i32 @memcmp(ptr %a, ptr %b, i64 %size)\n"
            << "  %eq = icmp eq i32 %c, 0\n"
            << "  %r = zext i1 %eq to i32\n"
            << "  ret i32 %r\n}\n\n";
      }
      functions_ << out.str();
    }
    return {hashName, equalName};
  }

  bool emitMapShim(const HirFunction &function, const std::string &sym,
                   const std::string &name) {
    const std::string method = methodLeaf(name);
    const std::string layout(kHashMapLlvm);
    const bool staticMethod = method == "empty" || method == "withCapacity" ||
                              method == "withCapacityIn";
    HirTypeId receiverTypeId;
    if (staticMethod) {
      if (!isHashMapType(function.returnType))
        return false;
      receiverTypeId = function.returnType;
    } else {
      if (function.parameters.empty() ||
          !isHashMapType(function.parameters[0].type))
        return false;
      receiverTypeId = function.parameters[0].type;
    }
    const auto typeArgs = namedTypeArguments(receiverTypeId);
    if (typeArgs.size() < 2)
      return false;
    const HirTypeId keyType = typeArgs[0];
    const HirTypeId valueType = typeArgs[1];
    const std::string keyLlvmType = llvmType(keyType, function.span);
    const std::string valueLlvmType = llvmType(valueType, function.span);
    const bool textKey = isSliceLikeType(keyType, function.span) ||
                         isStringBufferType(keyType);
    const std::string keySizeValue = llvmSizeOfExpr(keyLlvmType);
    const std::string keyAlignValue = llvmAlignOfExpr(keyLlvmType);
    const std::string valueSizeValue = llvmSizeOfExpr(valueLlvmType);
    const std::string valueAlignValue = llvmAlignOfExpr(valueLlvmType);
    std::ostringstream out;
    int next = 0;
    const auto tmp = [&]() { return "%z" + std::to_string(next++); };
    out << shimDefinitionPrefix(function) << functionSignature(function, true) << " {\nentry:\n";
    if (staticMethod) {
      ensureDeclaration(
          "@zeno_stage0_hash_map_init_default",
          "declare i32 @zeno_stage0_hash_map_init_default(ptr, i64, i64, i64, "
          "i64, ptr, ptr, ptr)");
      const auto callbacks = ensureMapCallbacks(textKey);
      const std::string slot = tmp();
      out << "  " << slot << " = alloca " << layout << "\n"
          << "  %zinit = call i32 @zeno_stage0_hash_map_init_default(ptr "
          << slot << ", i64 " << keySizeValue << ", i64 " << keyAlignValue
          << ", i64 " << valueSizeValue << ", i64 " << valueAlignValue
          << ", ptr " << callbacks.first << ", ptr " << callbacks.second
          << ", ptr null)\n";
      if (method != "empty") {
        ensureDeclaration("@zeno_stage0_hash_map_reserve",
                          "declare i32 @zeno_stage0_hash_map_reserve(ptr, i64)");
        const std::string capacity =
            shimI64(out, next, "%arg0", parameterLlvmType(function, 0));
        out << "  %zres = call i32 @zeno_stage0_hash_map_reserve(ptr " << slot
            << ", i64 " << capacity << ")\n";
      }
      const std::string loaded = tmp();
      out << "  " << loaded << " = load " << layout << ", ptr " << slot
          << "\n  ret " << layout << ' ' << loaded << "\n}\n\n";
      functions_ << out.str();
      return true;
    }
    const std::string receiverLlvm = parameterLlvmType(function, 0);
    if (method == "len" || method == "isEmpty") {
      std::string length;
      if (receiverLlvm == layout) {
        length = tmp();
        out << "  " << length << " = extractvalue " << layout << " %arg0, 5\n";
      } else if (receiverLlvm == "ptr") {
        const std::string lp = tmp();
        length = tmp();
        out << "  " << lp << " = getelementptr inbounds " << layout
            << ", ptr %arg0, i32 0, i32 5\n  " << length
            << " = load i64, ptr " << lp << "\n";
      } else {
        return false;
      }
      if (method == "len") {
        out << "  ret i64 " << length << "\n}\n\n";
      } else {
        const std::string eq = tmp();
        out << "  " << eq << " = icmp eq i64 " << length
            << ", 0\n  ret i1 " << eq << "\n}\n\n";
      }
      functions_ << out.str();
      return true;
    }
    if (method == "insert") {
      if (function.parameters.size() != 3 || receiverLlvm != "ptr")
        return false;
      if (taggedEnumKind(function.returnType) != TaggedEnumKind::Option)
        return false;
      const auto payloads =
          taggedPayloadTypes(function.returnType, TaggedEnumKind::Option);
      const HirTypeId payload =
          payloads.first ? *payloads.first : valueType;
      const std::string payloadLlvm = llvmType(payload, function.span);
      const std::string optionLlvm =
          llvmType(function.returnType, function.span);
      ensureDeclaration(
          "@zeno_stage0_hash_map_insert",
          "declare i32 @zeno_stage0_hash_map_insert(ptr, ptr, ptr, ptr, ptr)");
      const std::string keyType1 = parameterLlvmType(function, 1);
      const std::string valType1 = parameterLlvmType(function, 2);
      const std::string keySpill = tmp();
      const std::string valSpill = tmp();
      const std::string outValue = tmp();
      const std::string outRemoved = tmp();
      out << "  " << keySpill << " = alloca " << keyType1 << "\n"
          << "  store " << keyType1 << " %arg1, ptr " << keySpill << "\n"
          << "  " << valSpill << " = alloca " << valType1 << "\n"
          << "  store " << valType1 << " %arg2, ptr " << valSpill << "\n"
          << "  " << outValue << " = alloca " << payloadLlvm << "\n"
          << "  store " << payloadLlvm << " zeroinitializer, ptr " << outValue
          << "\n  " << outRemoved << " = alloca i32\n"
          << "  store i32 0, ptr " << outRemoved << "\n"
          << "  %zins = call i32 @zeno_stage0_hash_map_insert(ptr %arg0, ptr "
          << keySpill << ", ptr " << valSpill << ", ptr " << outValue
          << ", ptr " << outRemoved << ")\n";
      const std::string removed = tmp();
      const std::string some = tmp();
      out << "  " << removed << " = load i32, ptr " << outRemoved << "\n"
          << "  " << some << " = icmp ne i32 " << removed
          << ", 0\n  br i1 " << some << ", label %zm_ins_some, label "
             "%zm_ins_none\nzm_ins_some:\n";
      const std::string old = tmp();
      const std::string o0 = tmp();
      const std::string o1 = tmp();
      out << "  " << old << " = load " << payloadLlvm << ", ptr " << outValue
          << "\n  " << o0 << " = insertvalue " << optionLlvm
          << " zeroinitializer, i1 true, 0\n  " << o1
          << " = insertvalue " << optionLlvm << ' ' << o0 << ", "
          << payloadLlvm << ' ' << old << ", 1\n  ret " << optionLlvm << ' '
          << o1 << "\nzm_ins_none:\n  ret " << optionLlvm
          << " zeroinitializer\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (method == "find" || method == "get") {
      if (function.parameters.size() != 2)
        return false;
      const bool isGet = method == "get";
      if (taggedEnumKind(function.returnType) != TaggedEnumKind::Option)
        return false;
      std::string mapPtr = "%arg0";
      if (receiverLlvm == layout) {
        mapPtr = tmp();
        out << "  " << mapPtr << " = alloca " << layout << "\n"
            << "  store " << layout << " %arg0, ptr " << mapPtr << "\n";
      } else if (receiverLlvm != "ptr") {
        return false;
      }
      const std::string keyParamLlvm = parameterLlvmType(function, 1);
      const std::string keyLlvm = llvmType(keyType, function.span);
      const bool bothIntegers =
          keyParamLlvm.size() > 1 && keyParamLlvm[0] == 'i' &&
          keyLlvm.size() > 1 && keyLlvm[0] == 'i';
      const std::string spilledType =
          bothIntegers ? keyLlvm : keyParamLlvm;
      const std::string keyStored =
          bothIntegers ? shimIntegerCast(out, next, "%arg1", keyParamLlvm,
                                         keyLlvm)
                       : std::string("%arg1");
      const std::string keySpill = tmp();
      out << "  " << keySpill << " = alloca " << spilledType << "\n"
          << "  store " << spilledType << ' ' << keyStored << ", ptr "
          << keySpill << "\n";
      const std::string outValue = tmp();
      const std::string outFound = tmp();
      ensureDeclaration(
          "@zeno_stage0_hash_map_lookup",
          "declare i32 @zeno_stage0_hash_map_lookup(ptr, ptr, ptr, ptr)");
      out << "  " << outValue << " = alloca ptr\n"
          << "  store ptr null, ptr " << outValue << "\n  " << outFound
          << " = alloca i32\n  store i32 0, ptr " << outFound << "\n"
          << "  %zlook = call i32 @zeno_stage0_hash_map_lookup(ptr " << mapPtr
          << ", ptr " << keySpill << ", ptr " << outValue << ", ptr "
          << outFound << ")\n";
      const std::string found = tmp();
      const std::string some = tmp();
      const std::string optionLlvm =
          llvmType(function.returnType, function.span);
      const auto payloads =
          taggedPayloadTypes(function.returnType, TaggedEnumKind::Option);
      const HirTypeId payload =
          payloads.first ? *payloads.first : (isGet ? valueType : HirTypeId{});
      if (!payload.valid())
        return false;
      const std::string payloadLlvm = llvmType(payload, function.span);
      out << "  " << found << " = load i32, ptr " << outFound << "\n  " << some
          << " = icmp ne i32 " << found
          << ", 0\n  br i1 " << some
          << ", label %zm_find_some, label %zm_find_none\nzm_find_some:\n";
      const std::string valuePtr = tmp();
      const std::string o0 = tmp();
      const std::string o1 = tmp();
      out << "  " << valuePtr << " = load ptr, ptr " << outValue << "\n"
          << "  " << o0 << " = insertvalue " << optionLlvm
          << " zeroinitializer, i1 true, 0\n";
      if (isGet) {
        const std::string value = tmp();
        out << "  " << value << " = load " << payloadLlvm << ", ptr "
            << valuePtr << "\n  " << o1 << " = insertvalue " << optionLlvm
            << ' ' << o0 << ", " << payloadLlvm << ' ' << value
            << ", 1\n";
      } else {
        out << "  " << o1 << " = insertvalue " << optionLlvm << ' ' << o0
            << ", " << payloadLlvm << ' ' << valuePtr << ", 1\n";
      }
      out << "  ret " << optionLlvm << ' ' << o1
          << "\nzm_find_none:\n  ret " << optionLlvm
          << " zeroinitializer\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (method == "at" || method == "atMut") {
      if (function.parameters.size() != 2)
        return false;
      const bool borrow = function.returnMode != HirReturnMode::Owned;
      if (borrow) {
        out << "  ret ptr %arg1\n}\n\n";
      } else {
        const std::string resultType =
            llvmType(function.returnType, function.span, true);
        const std::string value = tmp();
        out << "  " << value << " = load " << resultType
            << ", ptr %arg1\n  ret " << resultType << ' ' << value
            << "\n}\n\n";
      }
      functions_ << out.str();
      return true;
    }
    if (method == "remove") {
      if (function.parameters.size() != 2 || receiverLlvm != "ptr")
        return false;
      if (taggedEnumKind(function.returnType) != TaggedEnumKind::Option)
        return false;
      const auto payloads =
          taggedPayloadTypes(function.returnType, TaggedEnumKind::Option);
      const HirTypeId payload =
          payloads.first ? *payloads.first : valueType;
      const std::string payloadLlvm = llvmType(payload, function.span);
      const std::string optionLlvm =
          llvmType(function.returnType, function.span);
      const std::string keyParamLlvm = parameterLlvmType(function, 1);
      const std::string keyLlvm = llvmType(keyType, function.span);
      const bool bothIntegers =
          keyParamLlvm.size() > 1 && keyParamLlvm[0] == 'i' &&
          keyLlvm.size() > 1 && keyLlvm[0] == 'i';
      const std::string spilledType =
          bothIntegers ? keyLlvm : keyParamLlvm;
      const std::string keyStored =
          bothIntegers ? shimIntegerCast(out, next, "%arg1", keyParamLlvm,
                                         keyLlvm)
                       : std::string("%arg1");
      const std::string keySpill = tmp();
      const std::string outValue = tmp();
      const std::string outRemoved = tmp();
      ensureDeclaration(
          "@zeno_stage0_hash_map_remove",
          "declare i32 @zeno_stage0_hash_map_remove(ptr, ptr, ptr, ptr, ptr)");
      out << "  " << keySpill << " = alloca " << spilledType << "\n"
          << "  store " << spilledType << ' ' << keyStored << ", ptr "
          << keySpill << "\n"
          << "  " << outValue << " = alloca " << payloadLlvm << "\n"
          << "  store " << payloadLlvm << " zeroinitializer, ptr " << outValue
          << "\n  " << outRemoved << " = alloca i32\n"
          << "  store i32 0, ptr " << outRemoved << "\n"
          << "  %zrem = call i32 @zeno_stage0_hash_map_remove(ptr %arg0, ptr "
          << keySpill << ", ptr null, ptr " << outValue << ", ptr "
          << outRemoved << ")\n";
      const std::string removed = tmp();
      const std::string some = tmp();
      out << "  " << removed << " = load i32, ptr " << outRemoved << "\n"
          << "  " << some << " = icmp ne i32 " << removed
          << ", 0\n  br i1 " << some << ", label %zm_rm_some, label "
             "%zm_rm_none\nzm_rm_some:\n";
      const std::string old = tmp();
      const std::string o0 = tmp();
      const std::string o1 = tmp();
      out << "  " << old << " = load " << payloadLlvm << ", ptr " << outValue
          << "\n  " << o0 << " = insertvalue " << optionLlvm
          << " zeroinitializer, i1 true, 0\n  " << o1
          << " = insertvalue " << optionLlvm << ' ' << o0 << ", "
          << payloadLlvm << ' ' << old << ", 1\n  ret " << optionLlvm << ' '
          << o1 << "\nzm_rm_none:\n  ret " << optionLlvm
          << " zeroinitializer\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (method == "drop") {
      ensureDeclaration("@zeno_stage0_hash_map_drop",
                        "declare void @zeno_stage0_hash_map_drop(ptr)");
      if (receiverLlvm == "ptr") {
        out << "  call void @zeno_stage0_hash_map_drop(ptr %arg0)\n"
            << "  ret void\n}\n\n";
      } else if (receiverLlvm == layout) {
        const std::string slot = tmp();
        out << "  " << slot << " = alloca " << layout << "\n"
            << "  store " << layout << " %arg0, ptr " << slot << "\n"
            << "  call void @zeno_stage0_hash_map_drop(ptr " << slot
            << ")\n  ret void\n}\n\n";
      } else {
        return false;
      }
      functions_ << out.str();
      return true;
    }
    return false;
  }

  bool emitWrapperShim(const HirFunction &function, const std::string &sym,
                       const std::string &name) {
    const std::string method = methodLeaf(name);
    std::ostringstream out;
    int next = 0;
    const auto tmp = [&]() { return "%z" + std::to_string(next++); };
    out << shimDefinitionPrefix(function) << functionSignature(function, true) << " {\nentry:\n";
    const HirBuiltinTypeRole returnRole = builtinRoleOf(function.returnType);
    const HirBuiltinTypeRole receiverRole =
        function.parameters.empty()
            ? HirBuiltinTypeRole::None
            : builtinRoleOf(function.parameters[0].type);
    if (method == "new" && returnRole == HirBuiltinTypeRole::Box) {
      const auto inner = wrapperInnerType(function.returnType);
      if (!inner || function.parameters.empty())
        return false;
      const std::string innerLlvm = llvmType(*inner, function.span);
      const std::string boxLlvm =
          llvmType(function.returnType, function.span);
      ensureDeclaration(
          "@zeno_stage0_box_init_copy_default",
          "declare i32 @zeno_stage0_box_init_copy_default(ptr, ptr, i64, i64)");
      const std::string value = tmp();
      const std::string box = tmp();
      const std::string loaded = tmp();
      out << "  " << value << " = alloca " << innerLlvm << "\n"
          << "  store " << innerLlvm << " %arg0, ptr " << value << "\n"
          << "  " << box << " = alloca " << boxLlvm << "\n"
          << "  store " << boxLlvm << " zeroinitializer, ptr " << box << "\n"
          << "  %zbox = call i32 @zeno_stage0_box_init_copy_default(ptr " << box
          << ", ptr " << value << ", i64 "
          << llvmSizeOfExpr(innerLlvm) << ", i64 "
          << llvmAlignOfExpr(innerLlvm) << ")\n"
          << "  " << loaded << " = load " << boxLlvm << ", ptr " << box
          << "\n  ret " << boxLlvm << ' ' << loaded << "\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (method == "new" && (returnRole == HirBuiltinTypeRole::Shared ||
                            returnRole == HirBuiltinTypeRole::Mutex)) {
      const auto inner = wrapperInnerType(function.returnType);
      if (!inner || function.parameters.empty())
        return false;
      const std::string innerLlvm = llvmType(*inner, function.span);
      if (returnRole == HirBuiltinTypeRole::Shared) {
        const std::string blockLlvm = "{ i64, " + innerLlvm + " }";
        ensureDeclaration(
            "@zeno_stage0_allocator_allocate",
            "declare ptr @zeno_stage0_allocator_allocate(i64, i64)");
        const std::string block = tmp();
        const std::string valuePtr = tmp();
        const std::string first = tmp();
        out << "  " << block
            << " = call ptr @zeno_stage0_allocator_allocate(i64 "
            << llvmSizeOfExpr(blockLlvm) << ", i64 "
            << llvmAlignOfExpr(blockLlvm) << ")\n"
            << "  store i64 1, ptr " << block << "\n  " << valuePtr
            << " = getelementptr inbounds { i64, " << innerLlvm << " }, ptr "
            << block << ", i32 0, i32 1\n  store " << innerLlvm
            << " %arg0, ptr " << valuePtr << "\n  " << first
            << " = insertvalue { ptr } zeroinitializer, ptr " << block
            << ", 0\n  ret { ptr } " << first << "\n}\n\n";
        functions_ << out.str();
        return true;
      }
      const std::string mutexLlvm =
          llvmType(function.returnType, function.span);
      ensureDeclaration("@zeno_stage0_mutex_create",
                        "declare i32 @zeno_stage0_mutex_create(ptr)");
      const std::string slot = tmp();
      const std::string mutex = tmp();
      const std::string a0 = tmp();
      const std::string a1 = tmp();
      out << "  " << slot << " = alloca ptr\n  store ptr null, ptr " << slot
          << "\n  %zmcreate = call i32 @zeno_stage0_mutex_create(ptr " << slot
          << ")\n  " << mutex << " = load ptr, ptr " << slot << "\n  " << a0
          << " = insertvalue " << mutexLlvm << " zeroinitializer, ptr " << mutex
          << ", 0\n  " << a1 << " = insertvalue " << mutexLlvm << ' ' << a0
          << ", " << innerLlvm << " %arg0, 1\n  ret " << mutexLlvm << ' ' << a1
          << "\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (receiverRole == HirBuiltinTypeRole::Mutex &&
        (method == "lock" || method == "tryLock")) {
      const std::string mutexLlvm =
          llvmType(function.parameters[0].type, function.span);
      const auto inner = wrapperInnerType(function.parameters[0].type);
      if (!inner)
        return false;
      const std::string innerLlvm = llvmType(*inner, function.span);
      const std::string mutexSlot = tmp();
      const std::string mutex = tmp();
      ensureDeclaration("@zeno_stage0_mutex_lock",
                        "declare i32 @zeno_stage0_mutex_lock(ptr)");
      out << "  " << mutexSlot << " = getelementptr inbounds " << mutexLlvm
          << ", ptr %arg0, i32 0, i32 0\n  " << mutex
          << " = load ptr, ptr " << mutexSlot << "\n";
      if (method == "lock") {
        const std::string status = tmp();
        const std::string valuePtr = tmp();
        const std::string g0 = tmp();
        const std::string g1 = tmp();
        out << "  " << status
            << " = call i32 @zeno_stage0_mutex_lock(ptr " << mutex << ")\n"
            << "  " << valuePtr << " = getelementptr inbounds " << mutexLlvm
            << ", ptr %arg0, i32 0, i32 1\n"
            << "  " << g0
            << " = insertvalue { ptr, ptr } zeroinitializer, ptr " << mutex
            << ", 0\n"
            << "  " << g1 << " = insertvalue { ptr, ptr } " << g0
            << ", ptr " << valuePtr << ", 1\n"
            << "  ret { ptr, ptr } " << g1 << "\n}\n\n";
      } else {
        ensureDeclaration("@zeno_stage0_mutex_try_lock",
                          "declare i32 @zeno_stage0_mutex_try_lock(ptr)");
        if (taggedEnumKind(function.returnType) != TaggedEnumKind::Option)
          return false;
        const std::string optionLlvm =
            llvmType(function.returnType, function.span);
        const std::string status = tmp();
        const std::string ok = tmp();
        const std::string valuePtr = tmp();
        const std::string g0 = tmp();
        const std::string g1 = tmp();
        const std::string o0 = tmp();
        const std::string o1 = tmp();
        out << "  " << status
            << " = call i32 @zeno_stage0_mutex_try_lock(ptr " << mutex
            << ")\n  " << ok << " = icmp eq i32 " << status
            << ", 0\n  br i1 " << ok
            << ", label %ztl_ok, label %ztl_none\nztl_none:\n  ret "
            << optionLlvm << " zeroinitializer\nztl_ok:\n  " << valuePtr
            << " = getelementptr inbounds " << mutexLlvm
            << ", ptr %arg0, i32 0, i32 1\n  " << g0
            << " = insertvalue { ptr, ptr } zeroinitializer, ptr " << mutex
            << ", 0\n  " << g1 << " = insertvalue { ptr, ptr } " << g0
            << ", ptr " << valuePtr << ", 1\n  " << o0
            << " = insertvalue " << optionLlvm
            << " zeroinitializer, i1 true, 0\n  " << o1
            << " = insertvalue " << optionLlvm << ' ' << o0
            << ", { ptr, ptr } " << g1 << ", 1\n  ret " << optionLlvm << ' '
            << o1 << "\n}\n\n";
      }
      functions_ << out.str();
      return true;
    }
    if (receiverRole == HirBuiltinTypeRole::MutexGuard &&
        (method == "unlock" || method == "drop")) {
      ensureDeclaration("@zeno_stage0_mutex_unlock",
                        "declare i32 @zeno_stage0_mutex_unlock(ptr)");
      const std::string receiverLlvm = parameterLlvmType(function, 0);
      std::string mutex;
      if (receiverLlvm == "{ ptr, ptr }") {
        mutex = tmp();
        out << "  " << mutex
            << " = extractvalue { ptr, ptr } %arg0, 0\n";
      } else if (receiverLlvm == "ptr") {
        const std::string slot = tmp();
        mutex = tmp();
        out << "  " << slot
            << " = getelementptr inbounds { ptr, ptr }, ptr %arg0, i32 0, i32 "
               "0\n  "
            << mutex << " = load ptr, ptr " << slot << "\n";
      } else {
        return false;
      }
      const std::string status = tmp();
      out << "  " << status
          << " = call i32 @zeno_stage0_mutex_unlock(ptr " << mutex
          << ")\n  ret void\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (receiverRole == HirBuiltinTypeRole::Shared &&
        method == "strongCount") {
      const std::string receiverLlvm = parameterLlvmType(function, 0);
      if (receiverLlvm != "{ ptr }")
        return false;
      const std::string block = tmp();
      const std::string count = tmp();
      out << "  " << block << " = extractvalue { ptr } %arg0, 0\n  " << count
          << " = load i64, ptr " << block << "\n  ret i64 " << count
          << "\n}\n\n";
      functions_ << out.str();
      return true;
    }
    return false;
  }

  bool emitArenaShim(const HirFunction &function, const std::string &sym,
                     const std::string &name) {
    const std::string method = methodLeaf(name);
    std::ostringstream out;
    int next = 0;
    const auto tmp = [&]() { return "%z" + std::to_string(next++); };
    if (method == "withCapacity" || method == "withCapacityIn") {
      if (!isArenaAllocatorType(
              taggedPayloadTypes(function.returnType, TaggedEnumKind::Result)
                  .first.value_or(HirTypeId{})))
        return false;
      if (taggedEnumKind(function.returnType) != TaggedEnumKind::Result)
        return false;
      const auto payloads =
          taggedPayloadTypes(function.returnType, TaggedEnumKind::Result);
      if (!payloads.first)
        return false;
      const std::string arenaLlvm = llvmType(*payloads.first, function.span);
      const std::string resultLlvm =
          llvmType(function.returnType, function.span);
      ensureDeclaration(
          "@zeno_stage0_allocator_allocate",
          "declare ptr @zeno_stage0_allocator_allocate(i64, i64)");
      ensureDeclaration(
          "@zeno_stage0_allocator_deallocate",
          "declare void @zeno_stage0_allocator_deallocate(ptr, i64, i64)");
      out << shimDefinitionPrefix(function) << functionSignature(function, true)
          << " {\nentry:\n";
      const std::string res = tmp();
      const std::string state = tmp();
      const std::string stateNull = tmp();
      const std::string cap0 =
          shimI64(out, next, "%arg0", parameterLlvmType(function, 0));
      const std::string capZero = tmp();
      const std::string allocSize = tmp();
      const std::string buffer = tmp();
      const std::string bufNull = tmp();
      out << "  " << res << " = alloca " << resultLlvm << "\n"
          << "  store " << resultLlvm << " zeroinitializer, ptr " << res
          << "\n  " << state
          << " = call ptr @zeno_stage0_allocator_allocate(i64 24, i64 8)\n  "
          << stateNull << " = icmp eq ptr " << state
          << ", null\n  br i1 " << stateNull
          << ", label %zarena_fail, label %zarena_ok\nzarena_ok:\n"
          << "  store { ptr, i64, i64 } zeroinitializer, ptr " << state << "\n"
          << "  " << capZero << " = icmp eq i64 " << cap0 << ", 0\n  "
          << allocSize << " = select i1 " << capZero << ", i64 1, i64 " << cap0
          << "\n  " << buffer
          << " = call ptr @zeno_stage0_allocator_allocate(i64 " << allocSize
          << ", i64 8)\n  " << bufNull << " = icmp eq ptr " << buffer
          << ", null\n  br i1 " << bufNull
          << ", label %zarena_fail2, label %zarena_bufok\nzarena_bufok:\n";
      const std::string p0 = tmp();
      const std::string p1 = tmp();
      const std::string tagPtr = tmp();
      const std::string arena = tmp();
      const std::string payloadPtr = tmp();
      const std::string successLoaded = tmp();
      const std::string failLoaded = tmp();
      out << "  " << p0 << " = getelementptr inbounds { ptr, i64, i64 }, ptr "
          << state << ", i32 0, i32 0\n  store ptr " << buffer << ", ptr " << p0
          << "\n  " << p1
          << " = getelementptr inbounds { ptr, i64, i64 }, ptr " << state
          << ", i32 0, i32 1\n  store i64 " << cap0 << ", ptr " << p1 << "\n  "
          << arena << " = insertvalue " << arenaLlvm
          << " zeroinitializer, ptr " << state << ", 0\n  " << tagPtr
          << " = getelementptr inbounds " << resultLlvm << ", ptr " << res
          << ", i32 0, i32 0\n  store i1 true, ptr " << tagPtr << "\n  "
          << payloadPtr << " = getelementptr inbounds " << resultLlvm
          << ", ptr " << res << ", i32 0, i32 1\n  store " << arenaLlvm << ' '
          << arena << ", ptr " << payloadPtr << "\n  " << successLoaded
          << " = load " << resultLlvm << ", ptr " << res << "\n  ret "
          << resultLlvm << ' ' << successLoaded << "\nzarena_fail2:\n"
          << "  call void @zeno_stage0_allocator_deallocate(ptr " << state
          << ", i64 24, i64 8)\n  br label %zarena_fail\nzarena_fail:\n  "
          << failLoaded << " = load " << resultLlvm << ", ptr " << res << "\n  ret "
          << resultLlvm << ' ' << failLoaded << "\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (function.parameters.empty() ||
        !isArenaAllocatorType(function.parameters[0].type))
      return false;
    out << shimDefinitionPrefix(function) << functionSignature(function, true) << " {\nentry:\n";
    const std::string receiverLlvm = parameterLlvmType(function, 0);
    auto loadState = [&](std::string &state) -> bool {
      if (receiverLlvm == "{ ptr }") {
        state = tmp();
        out << "  " << state << " = extractvalue { ptr } %arg0, 0\n";
        return true;
      }
      if (receiverLlvm == "ptr") {
        state = tmp();
        out << "  " << state << " = load ptr, ptr %arg0\n";
        return true;
      }
      return false;
    };
    if (method == "handle") {
      std::string state;
      if (!loadState(state))
        return false;
      const std::string result = tmp();
      out << "  " << result
          << " = insertvalue { ptr } zeroinitializer, ptr " << state
          << ", 0\n  ret { ptr } " << result << "\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (method == "reset") {
      std::string state;
      if (!loadState(state))
        return false;
      const std::string usedSlot = tmp();
      out << "  " << usedSlot
          << " = getelementptr inbounds { ptr, i64, i64 }, ptr " << state
          << ", i32 0, i32 2\n  store i64 0, ptr " << usedSlot
          << "\n  ret void\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (method == "drop") {
      std::string state;
      if (!loadState(state))
        return false;
      ensureDeclaration(
          "@zeno_stage0_allocator_deallocate",
          "declare void @zeno_stage0_allocator_deallocate(ptr, i64, i64)");
      const std::string isNull = tmp();
      const std::string buffer = tmp();
      const std::string capSlot = tmp();
      const std::string cap = tmp();
      const std::string capZero = tmp();
      const std::string freeSize = tmp();
      out << "  " << isNull << " = icmp eq ptr " << state
          << ", null\n  br i1 " << isNull
          << ", label %zarena_drop_done, label %zarena_drop_free\n"
          << "zarena_drop_free:\n  " << buffer
          << " = load ptr, ptr " << state << "\n  " << capSlot
          << " = getelementptr inbounds { ptr, i64, i64 }, ptr " << state
          << ", i32 0, i32 1\n  " << cap << " = load i64, ptr " << capSlot
          << "\n  " << capZero << " = icmp eq i64 " << cap << ", 0\n  "
          << freeSize << " = select i1 " << capZero << ", i64 1, i64 " << cap
          << "\n  call void @zeno_stage0_allocator_deallocate(ptr " << buffer
          << ", i64 " << freeSize
          << ", i64 8)\n  call void @zeno_stage0_allocator_deallocate(ptr "
          << state << ", i64 24, i64 8)\n  br label %zarena_drop_done\n"
          << "zarena_drop_done:\n  ret void\n}\n\n";
      functions_ << out.str();
      return true;
    }
    return false;
  }

  bool emitThreadShim(const HirFunction &function, const std::string &sym,
                      const std::string &name) {
    const std::string method = methodLeaf(name);
    std::ostringstream out;
    int next = 0;
    const auto tmp = [&]() { return "%z" + std::to_string(next++); };
    if (method == "spawn" && function.parameters.size() == 1 &&
        parameterLlvmType(function, 0) == "ptr" &&
        taggedEnumKind(function.returnType) == TaggedEnumKind::Result) {
      const auto payloads =
          taggedPayloadTypes(function.returnType, TaggedEnumKind::Result);
      if (!payloads.first || !isThreadHandleType(*payloads.first))
        return false;
      const auto handleArgs = namedTypeArguments(*payloads.first);
      HirTypeId resultTypeId;
      if (!handleArgs.empty())
        resultTypeId = handleArgs[0];
      else
        resultTypeId = findPrimitiveType(HirPrimitiveKind::Unit);
      const bool unitResult =
          !resultTypeId.valid() || isUnit(resultTypeId, function.span);
      const std::string resultLlvm = unitResult
                                        ? std::string("void")
                                        : llvmType(resultTypeId, function.span);
      const std::string blockLlvm =
          unitResult ? std::string("{ ptr }")
                     : ("{ ptr, " + resultLlvm + " }");
      const std::string blockSize = llvmSizeOfExpr(blockLlvm);
      const std::string blockAlignment = llvmAlignOfExpr(blockLlvm);
      const std::string trampoline = llvmName(
          ".zeno.thread.trampoline." + std::to_string(function.id.value));
      if (emittedShimHelpers_.insert(trampoline).second) {
        std::ostringstream tramp;
        tramp << "define private void " << trampoline << "(ptr %ctx) {\n"
              << "entry:\n  %job = load ptr, ptr %ctx\n";
        if (unitResult) {
          tramp << "  call void %job()\n";
        } else {
          tramp << "  %result = call " << resultLlvm << " %job()\n"
                << "  %resultSlot = getelementptr inbounds { ptr, "
                << resultLlvm << " }, ptr %ctx, i32 0, i32 1\n"
                << "  store " << resultLlvm << " %result, ptr %resultSlot\n";
        }
        tramp << "  ret void\n}\n\n";
        functions_ << tramp.str();
      }
      ensureDeclaration(
          "@zeno_stage0_allocator_allocate",
          "declare ptr @zeno_stage0_allocator_allocate(i64, i64)");
      ensureDeclaration(
          "@zeno_stage0_thread_spawn",
          "declare i32 @zeno_stage0_thread_spawn(ptr, ptr, ptr)");
      const std::string handleLlvm =
          llvmType(*payloads.first, function.span);
      const std::string resultPackLlvm =
          llvmType(function.returnType, function.span);
      out << shimDefinitionPrefix(function) << functionSignature(function, true)
          << " {\nentry:\n";
      const std::string ctx = tmp();
      const std::string resultSlot = tmp();
      const std::string threadSlot = tmp();
      const std::string status = tmp();
      const std::string thread = tmp();
      const std::string ok = tmp();
      out << "  " << ctx
          << " = call ptr @zeno_stage0_allocator_allocate(i64 " << blockSize
          << ", i64 " << blockAlignment << ")\n  store ptr %arg0, ptr " << ctx
          << "\n";
      if (!unitResult)
        out << "  " << resultSlot << " = getelementptr inbounds " << blockLlvm
            << ", ptr " << ctx << ", i32 0, i32 1\n"
            << "  store " << resultLlvm << " zeroinitializer, ptr "
            << resultSlot << "\n";
      out << "  " << threadSlot << " = alloca ptr\n  store ptr null, ptr "
          << threadSlot << "\n  " << status
          << " = call i32 @zeno_stage0_thread_spawn(ptr " << trampoline
          << ", ptr " << ctx << ", ptr " << threadSlot << ")\n  " << thread
          << " = load ptr, ptr " << threadSlot << "\n  " << ok
          << " = icmp eq i32 " << status
          << ", 0\n  br i1 " << ok
          << ", label %zth_spawn_ok, label %zth_spawn_err\nzth_spawn_ok:\n";
      const std::string h0 = tmp();
      const std::string h1 = tmp();
      const std::string r0 = tmp();
      const std::string r1 = tmp();
      out << "  " << h0 << " = insertvalue " << handleLlvm
          << " zeroinitializer, ptr " << thread << ", 0\n  " << h1
          << " = insertvalue " << handleLlvm << ' ' << h0 << ", ptr " << ctx
          << ", 1\n  " << r0 << " = insertvalue " << resultPackLlvm
          << " zeroinitializer, i1 true, 0\n  " << r1
          << " = insertvalue " << resultPackLlvm << ' ' << r0 << ", "
          << handleLlvm << ' ' << h1 << ", 1\n  ret " << resultPackLlvm << ' '
          << r1 << "\nzth_spawn_err:\n  ret " << resultPackLlvm
          << " zeroinitializer\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (method == "join" && function.parameters.size() == 1 &&
        isThreadHandleType(function.parameters[0].type) &&
        taggedEnumKind(function.returnType) == TaggedEnumKind::Result) {
      const auto handleArgs = namedTypeArguments(function.parameters[0].type);
      HirTypeId resultTypeId;
      if (!handleArgs.empty())
        resultTypeId = handleArgs[0];
      else
        resultTypeId = findPrimitiveType(HirPrimitiveKind::Unit);
      const bool unitResult =
          !resultTypeId.valid() || isUnit(resultTypeId, function.span);
      const std::string resultValLlvm =
          unitResult ? std::string() : llvmType(resultTypeId, function.span);
      const std::string blockLlvm =
          unitResult ? std::string("{ ptr }")
                     : ("{ ptr, " + resultValLlvm + " }");
      const std::string blockSize = llvmSizeOfExpr(blockLlvm);
      const std::string blockAlignment = llvmAlignOfExpr(blockLlvm);
      const auto payloads =
          taggedPayloadTypes(function.returnType, TaggedEnumKind::Result);
      if (!payloads.first || !payloads.second)
        return false;
      const std::string payloadLlvm = llvmType(*payloads.first, function.span);
      const std::string errorLlvm = llvmType(*payloads.second, function.span);
      const std::string resultPackLlvm =
          llvmType(function.returnType, function.span);
      ensureDeclaration("@zeno_stage0_thread_join",
                        "declare i32 @zeno_stage0_thread_join(ptr)");
      ensureDeclaration(
          "@zeno_stage0_allocator_deallocate",
          "declare void @zeno_stage0_allocator_deallocate(ptr, i64, i64)");
      const std::string receiverLlvm = parameterLlvmType(function, 0);
      if (receiverLlvm != "{ ptr, ptr }")
        return false;
      out << shimDefinitionPrefix(function) << functionSignature(function, true)
          << " {\nentry:\n";
      const std::string thread = tmp();
      const std::string ctx = tmp();
      const std::string status = tmp();
      const std::string ok = tmp();
      out << "  " << thread
          << " = extractvalue { ptr, ptr } %arg0, 0\n  " << ctx
          << " = extractvalue { ptr, ptr } %arg0, 1\n  " << status
          << " = call i32 @zeno_stage0_thread_join(ptr " << thread << ")\n  "
          << ok << " = icmp eq i32 " << status
          << ", 0\n  br i1 " << ok
          << ", label %zth_join_ok, label %zth_join_err\nzth_join_ok:\n";
      const std::string valueSlot = tmp();
      const std::string value = tmp();
      const std::string r0 = tmp();
      const std::string r1 = tmp();
      if (!unitResult) {
        out << "  " << valueSlot
            << " = getelementptr inbounds " << blockLlvm << ", ptr " << ctx
            << ", i32 0, i32 1\n  " << value << " = load " << resultValLlvm
            << ", ptr " << valueSlot << "\n";
      }
      out << "  call void @zeno_stage0_allocator_deallocate(ptr " << ctx
          << ", i64 " << blockSize << ", i64 " << blockAlignment << ")\n  "
          << r0 << " = insertvalue " << resultPackLlvm
          << " zeroinitializer, i1 true, 0\n";
      if (unitResult) {
        out << "  ret " << resultPackLlvm << ' ' << r0 << "\n";
      } else {
        out << "  " << r1 << " = insertvalue " << resultPackLlvm << ' ' << r0
            << ", " << payloadLlvm << ' ' << value << ", 1\n  ret "
            << resultPackLlvm << ' ' << r1 << "\n";
      }
      out << "zth_join_err:\n  call void @zeno_stage0_allocator_deallocate(ptr "
          << ctx << ", i64 " << blockSize << ", i64 " << blockAlignment
          << ")\n";
      if (errorLlvm.starts_with("%type.")) {
        const std::string err = tmp();
        const std::string wrapped = tmp();
        out << "  " << err << " = insertvalue " << errorLlvm
            << " zeroinitializer, i32 1, 0\n  " << wrapped
            << " = insertvalue " << resultPackLlvm << " zeroinitializer, "
            << errorLlvm << ' ' << err << ", 2\n  ret " << resultPackLlvm << ' '
            << wrapped << "\n";
      } else {
        out << "  ret " << resultPackLlvm << " zeroinitializer\n";
      }
      out << "}\n\n";
      functions_ << out.str();
      return true;
    }
    return false;
  }

  bool emitOsShim(const HirFunction &function, const std::string &sym,
                  const std::string &name) {
    const auto matches = [&](std::string_view module,
                             std::string_view functionName) {
      const std::string full =
          std::string(module) + "." + std::string(functionName);
      return name == "std." + full || name == full ||
             name.ends_with("." + full);
    };
    std::ostringstream out;
    int next = 0;
    const auto tmp = [&]() { return "%z" + std::to_string(next++); };
    const auto errorValue = [&](const std::string &status,
                                const std::string &errorTypeLlvm) {
      std::string code = tmp();
      out << "  " << code << " = add i32 0, 7\n";
      const auto branchMap = [&](int from, int to) {
        const std::string cmp = tmp();
        const std::string sel = tmp();
        out << "  " << cmp << " = icmp eq i32 " << status << ", " << from
            << "\n  " << sel << " = select i1 " << cmp << ", i32 " << to
            << ", i32 " << code << "\n";
        code = sel;
      };
      branchMap(2, 0);
      branchMap(3, 1);
      branchMap(4, 2);
      branchMap(1, 3);
      branchMap(5, 4);
      branchMap(6, 5);
      branchMap(7, 6);
      if (errorTypeLlvm.starts_with("%type.")) {
        const std::string value = tmp();
        out << "  " << value << " = insertvalue " << errorTypeLlvm
            << " zeroinitializer, i32 " << code << ", 0\n";
        return value;
      }
      return code;
    };
    if (matches("io", "println") || matches("io", "print") ||
        matches("io", "eprintln") || matches("io", "eprint")) {
      return false;
    }
    if (matches("fs", "readToString")) {
      if (function.parameters.size() != 1 ||
          parameterLlvmType(function, 0) != "{ ptr, i64 }")
        return false;
      if (taggedEnumKind(function.returnType) != TaggedEnumKind::Result)
        return false;
      const auto payloads =
          taggedPayloadTypes(function.returnType, TaggedEnumKind::Result);
      if (!payloads.first || !payloads.second)
        return false;
      const std::string resultLlvm =
          llvmType(function.returnType, function.span);
      const std::string stringLlvm = llvmType(*payloads.first, function.span);
      const std::string errorLlvm = llvmType(*payloads.second, function.span);
      ensureDeclaration(
          "@zeno_stage0_fs_read_all",
          "declare i32 @zeno_stage0_fs_read_all({ ptr, i64 }, ptr)");
      ensureDeclaration(
          "@zeno_stage0_host_buffer_free",
          "declare void @zeno_stage0_host_buffer_free(ptr)");
      ensureDeclaration(
          "@zeno_stage0_string_buffer_init_default",
          "declare i32 @zeno_stage0_string_buffer_init_default(ptr)");
      ensureDeclaration(
          "@zeno_stage0_string_buffer_push",
          "declare i32 @zeno_stage0_string_buffer_push(ptr, ptr, i64)");
      const std::string res = tmp();
      const std::string host = tmp();
      const std::string status = tmp();
      const std::string ok = tmp();
      out << shimDefinitionPrefix(function) << functionSignature(function, true)
          << " {\nentry:\n  " << res << " = alloca " << resultLlvm << "\n"
          << "  store " << resultLlvm << " zeroinitializer, ptr " << res
          << "\n  " << host << " = alloca { ptr, i64, i64 }\n"
          << "  store { ptr, i64, i64 } zeroinitializer, ptr " << host << "\n  "
          << status << " = call i32 @zeno_stage0_fs_read_all({ ptr, i64 } "
             "%arg0, ptr "
          << host << ")\n  " << ok << " = icmp eq i32 " << status
          << ", 0\n  br i1 " << ok
          << ", label %zos_read_ok, label %zos_read_err\nzos_read_ok:\n";
      const std::string dataSlot = tmp();
      const std::string lenSlot = tmp();
      const std::string data = tmp();
      const std::string length = tmp();
      const std::string strSlot = tmp();
      const std::string strVal = tmp();
      const std::string tagPtr = tmp();
      const std::string okPtr = tmp();
      out << "  " << dataSlot
          << " = getelementptr inbounds { ptr, i64, i64 }, ptr " << host
          << ", i32 0, i32 0\n  " << data << " = load ptr, ptr " << dataSlot
          << "\n  " << lenSlot
          << " = getelementptr inbounds { ptr, i64, i64 }, ptr " << host
          << ", i32 0, i32 1\n  " << length << " = load i64, ptr " << lenSlot
          << "\n  " << strSlot << " = alloca " << stringLlvm << "\n"
          << "  %zos_sinit = call i32 "
             "@zeno_stage0_string_buffer_init_default(ptr "
          << strSlot << ")\n  %zos_spush = call i32 "
             "@zeno_stage0_string_buffer_push(ptr "
          << strSlot << ", ptr " << data << ", i64 " << length << ")\n  "
          << strVal << " = load " << stringLlvm << ", ptr " << strSlot
          << "\n  call void @zeno_stage0_host_buffer_free(ptr " << host
          << ")\n  " << tagPtr << " = getelementptr inbounds " << resultLlvm
          << ", ptr " << res << ", i32 0, i32 0\n  store i1 true, ptr "
          << tagPtr << "\n  " << okPtr << " = getelementptr inbounds "
          << resultLlvm << ", ptr " << res << ", i32 0, i32 1\n  store "
          << stringLlvm << ' ' << strVal << ", ptr " << okPtr
          << "\n  br label %zos_read_done\nzos_read_err:\n";
      const std::string errVal = errorValue(status, errorLlvm);
      const std::string errPtr = tmp();
      out << "  call void @zeno_stage0_host_buffer_free(ptr " << host << ")\n  "
          << errPtr << " = getelementptr inbounds " << resultLlvm << ", ptr "
          << res << ", i32 0, i32 2\n  store " << errorLlvm << ' ' << errVal
          << ", ptr " << errPtr
          << "\n  br label %zos_read_done\nzos_read_done:\n";
      const std::string loaded = tmp();
      out << "  " << loaded << " = load " << resultLlvm << ", ptr " << res
          << "\n  ret " << resultLlvm << ' ' << loaded << "\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (matches("fs", "writeAll") || matches("fs", "writeText") ||
        matches("fs", "writeBytes") || matches("fs", "writeAtomic")) {
      if (function.parameters.size() != 2 ||
          parameterLlvmType(function, 0) != "{ ptr, i64 }" ||
          parameterLlvmType(function, 1) != "{ ptr, i64 }")
        return false;
      if (taggedEnumKind(function.returnType) != TaggedEnumKind::Result)
        return false;
      const auto payloads =
          taggedPayloadTypes(function.returnType, TaggedEnumKind::Result);
      if (!payloads.first || !payloads.second)
        return false;
      const std::string resultLlvm =
          llvmType(function.returnType, function.span);
      const std::string payloadLlvm = llvmType(*payloads.first, function.span);
      const std::string errorLlvm = llvmType(*payloads.second, function.span);
      const bool atomic = matches("fs", "writeAtomic");
      const std::string runtimeName =
          atomic ? "zeno_stage0_fs_write_atomic" : "zeno_stage0_fs_write_all";
      ensureDeclaration(
          "@" + runtimeName,
          "declare i32 @" + runtimeName + "({ ptr, i64 }, { ptr, i64 })");
      const std::string res = tmp();
      const std::string status = tmp();
      const std::string ok = tmp();
      out << shimDefinitionPrefix(function) << functionSignature(function, true)
          << " {\nentry:\n  " << res << " = alloca " << resultLlvm << "\n"
          << "  store " << resultLlvm << " zeroinitializer, ptr " << res
          << "\n  " << status << " = call i32 @" << runtimeName
          << "({ ptr, i64 } %arg0, { ptr, "
             "i64 } %arg1)\n  "
          << ok << " = icmp eq i32 " << status << ", 0\n  br i1 " << ok
          << ", label %zos_write_ok, label %zos_write_err\nzos_write_ok:\n";
      const std::string tagPtr = tmp();
      const std::string okPtr = tmp();
      out << "  " << tagPtr << " = getelementptr inbounds " << resultLlvm
          << ", ptr " << res << ", i32 0, i32 0\n  store i1 true, ptr "
          << tagPtr << "\n  " << okPtr << " = getelementptr inbounds "
          << resultLlvm << ", ptr " << res << ", i32 0, i32 1\n  store "
          << payloadLlvm << " zeroinitializer, ptr " << okPtr
          << "\n  br label %zos_write_done\nzos_write_err:\n";
      const std::string errVal = errorValue(status, errorLlvm);
      const std::string errPtr = tmp();
      out << "  " << errPtr << " = getelementptr inbounds " << resultLlvm
          << ", ptr " << res << ", i32 0, i32 2\n  store " << errorLlvm << ' '
          << errVal << ", ptr " << errPtr
          << "\n  br label %zos_write_done\nzos_write_done:\n";
      const std::string loaded = tmp();
      out << "  " << loaded << " = load " << resultLlvm << ", ptr " << res
          << "\n  ret " << resultLlvm << ' ' << loaded << "\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (matches("fs", "createDirAll") || matches("fs", "removeFile")) {
      if (function.parameters.size() != 1 ||
          parameterLlvmType(function, 0) != "{ ptr, i64 }")
        return false;
      if (taggedEnumKind(function.returnType) != TaggedEnumKind::Result)
        return false;
      const auto payloads =
          taggedPayloadTypes(function.returnType, TaggedEnumKind::Result);
      if (!payloads.first || !payloads.second)
        return false;
      const std::string resultLlvm =
          llvmType(function.returnType, function.span);
      const std::string payloadLlvm = llvmType(*payloads.first, function.span);
      const std::string errorLlvm = llvmType(*payloads.second, function.span);
      const std::string runtimeName =
          matches("fs", "createDirAll") ? "zeno_stage0_fs_create_dir_all"
                                        : "zeno_stage0_fs_remove_file";
      ensureDeclaration("@" + runtimeName,
                        "declare i32 @" + runtimeName + "({ ptr, i64 })");
      const std::string res = tmp();
      const std::string status = tmp();
      const std::string ok = tmp();
      out << shimDefinitionPrefix(function) << functionSignature(function, true)
          << " {\nentry:\n  " << res << " = alloca " << resultLlvm << "\n"
          << "  store " << resultLlvm << " zeroinitializer, ptr " << res
          << "\n  " << status << " = call i32 @" << runtimeName
          << "({ ptr, i64 } %arg0)\n  " << ok << " = icmp eq i32 " << status
          << ", 0\n  br i1 " << ok
          << ", label %zos_fs_ok, label %zos_fs_err\nzos_fs_ok:\n";
      const std::string tagPtr = tmp();
      const std::string okPtr = tmp();
      out << "  " << tagPtr << " = getelementptr inbounds " << resultLlvm
          << ", ptr " << res << ", i32 0, i32 0\n  store i1 true, ptr "
          << tagPtr << "\n  " << okPtr << " = getelementptr inbounds "
          << resultLlvm << ", ptr " << res << ", i32 0, i32 1\n  store "
          << payloadLlvm << " zeroinitializer, ptr " << okPtr
          << "\n  br label %zos_fs_done\nzos_fs_err:\n";
      const std::string errVal = errorValue(status, errorLlvm);
      const std::string errPtr = tmp();
      out << "  " << errPtr << " = getelementptr inbounds " << resultLlvm
          << ", ptr " << res << ", i32 0, i32 2\n  store " << errorLlvm << ' '
          << errVal << ", ptr " << errPtr
          << "\n  br label %zos_fs_done\nzos_fs_done:\n";
      const std::string loaded = tmp();
      out << "  " << loaded << " = load " << resultLlvm << ", ptr " << res
          << "\n  ret " << resultLlvm << ' ' << loaded << "\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (matches("fs", "exists")) {
      if (function.parameters.size() != 1 ||
          parameterLlvmType(function, 0) != "{ ptr, i64 }")
        return false;
      ensureDeclaration(
          "@zeno_stage0_fs_exists",
          "declare i32 @zeno_stage0_fs_exists({ ptr, i64 }, ptr)");
      const std::string flag = tmp();
      const std::string status = tmp();
      const std::string loaded = tmp();
      const std::string statusOk = tmp();
      const std::string nonZero = tmp();
      const std::string both = tmp();
      out << shimDefinitionPrefix(function) << functionSignature(function, true)
          << " {\nentry:\n  " << flag << " = alloca i32\n  store i32 0, ptr "
          << flag << "\n  " << status
          << " = call i32 @zeno_stage0_fs_exists({ ptr, i64 } %arg0, ptr "
          << flag << ")\n  " << loaded << " = load i32, ptr " << flag << "\n  "
          << statusOk << " = icmp eq i32 " << status << ", 0\n  " << nonZero
          << " = icmp ne i32 " << loaded << ", 0\n  " << both
          << " = and i1 " << statusOk << ", " << nonZero
          << "\n  ret i1 " << both << "\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (matches("fs", "metadata")) {
      if (function.parameters.size() != 1 ||
          parameterLlvmType(function, 0) != "{ ptr, i64 }")
        return false;
      if (taggedEnumKind(function.returnType) != TaggedEnumKind::Result)
        return false;
      const auto payloads =
          taggedPayloadTypes(function.returnType, TaggedEnumKind::Result);
      if (!payloads.first || !payloads.second)
        return false;
      const std::string resultLlvm =
          llvmType(function.returnType, function.span);
      const std::string metadataLlvm =
          llvmType(*payloads.first, function.span);
      const std::string errorLlvm = llvmType(*payloads.second, function.span);
      ensureDeclaration(
          "@zeno_stage0_fs_metadata",
          "declare i32 @zeno_stage0_fs_metadata({ ptr, i64 }, ptr)");
      const std::string res = tmp();
      const std::string meta = tmp();
      const std::string status = tmp();
      const std::string ok = tmp();
      out << shimDefinitionPrefix(function) << functionSignature(function, true)
          << " {\nentry:\n  " << res << " = alloca " << resultLlvm << "\n"
          << "  store " << resultLlvm << " zeroinitializer, ptr " << res
          << "\n  " << meta
          << " = alloca { i32, i32, i64, i64 }\n  store { i32, i32, i64, i64 "
             "} zeroinitializer, ptr "
          << meta << "\n  " << status
          << " = call i32 @zeno_stage0_fs_metadata({ ptr, i64 } %arg0, ptr "
          << meta << ")\n  " << ok << " = icmp eq i32 " << status
          << ", 0\n  br i1 " << ok
          << ", label %zos_meta_ok, label %zos_meta_err\nzos_meta_ok:\n";
      const std::string metaVal = tmp();
      const std::string tagPtr = tmp();
      const std::string okPtr = tmp();
      out << "  " << metaVal << " = load " << metadataLlvm << ", ptr " << meta
          << "\n  " << tagPtr << " = getelementptr inbounds " << resultLlvm
          << ", ptr " << res << ", i32 0, i32 0\n  store i1 true, ptr "
          << tagPtr << "\n  " << okPtr << " = getelementptr inbounds "
          << resultLlvm << ", ptr " << res << ", i32 0, i32 1\n  store "
          << metadataLlvm << ' ' << metaVal << ", ptr " << okPtr
          << "\n  br label %zos_meta_done\nzos_meta_err:\n";
      const std::string errVal = errorValue(status, errorLlvm);
      const std::string errPtr = tmp();
      out << "  " << errPtr << " = getelementptr inbounds " << resultLlvm
          << ", ptr " << res << ", i32 0, i32 2\n  store " << errorLlvm << ' '
          << errVal << ", ptr " << errPtr
          << "\n  br label %zos_meta_done\nzos_meta_done:\n";
      const std::string loaded = tmp();
      out << "  " << loaded << " = load " << resultLlvm << ", ptr " << res
          << "\n  ret " << resultLlvm << ' ' << loaded << "\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (matches("fs", "readDir")) {
      if (function.parameters.size() != 1 ||
          parameterLlvmType(function, 0) != "{ ptr, i64 }")
        return false;
      if (taggedEnumKind(function.returnType) != TaggedEnumKind::Result)
        return false;
      const auto payloads =
          taggedPayloadTypes(function.returnType, TaggedEnumKind::Result);
      if (!payloads.first || !payloads.second || !isVectorType(*payloads.first))
        return false;
      const auto vecArgs = namedTypeArguments(*payloads.first);
      if (vecArgs.empty())
        return false;
      const HirTypeId entryType = vecArgs[0];
      const std::string resultLlvm =
          llvmType(function.returnType, function.span);
      const std::string vecLlvm = llvmType(*payloads.first, function.span);
      const std::string entryLlvm = llvmType(entryType, function.span);
      const std::string errorLlvm = llvmType(*payloads.second, function.span);
      // Resolve the nested PathBuf layout for DirEntry field 1.
      std::string pathLlvm;
      if (const auto *entryNode = module_.hir.find(resolveAliasType(entryType))) {
        if (const auto *namedEntry =
                std::get_if<HirNamedType>(&entryNode->payload)) {
          if (const auto *declaration =
                  module_.hir.find(namedEntry->declaration)) {
            if (const auto *structDecl =
                    std::get_if<HirStructDeclaration>(&declaration->payload)) {
              for (const auto &field : structDecl->fields) {
                if (field.index == 1) {
                  pathLlvm = llvmType(field.type, field.span);
                  break;
                }
              }
            }
          }
        }
      }
      if (pathLlvm.empty())
        return false;
      ensureDeclaration(
          "@zeno_stage0_fs_read_dir",
          "declare i32 @zeno_stage0_fs_read_dir({ ptr, i64 }, ptr)");
      ensureDeclaration("@zeno_stage0_fs_dir_list_free",
                        "declare void @zeno_stage0_fs_dir_list_free(ptr)");
      ensureDeclaration(
          "@zeno_stage0_string_buffer_init_default",
          "declare i32 @zeno_stage0_string_buffer_init_default(ptr)");
      ensureDeclaration(
          "@zeno_stage0_string_buffer_push",
          "declare i32 @zeno_stage0_string_buffer_push(ptr, ptr, i64)");
      ensureDeclaration("@zeno_stage0_vector_init_default",
                        "declare i32 @zeno_stage0_vector_init_default(ptr, "
                        "i64, i64)");
      ensureDeclaration("@zeno_stage0_vector_push",
                        "declare i32 @zeno_stage0_vector_push(ptr, ptr)");
      const std::string res = tmp();
      const std::string list = tmp();
      const std::string status = tmp();
      const std::string ok = tmp();
      const std::string vec = tmp();
      out << shimDefinitionPrefix(function) << functionSignature(function, true)
          << " {\nentry:\n  " << res << " = alloca " << resultLlvm << "\n"
          << "  store " << resultLlvm << " zeroinitializer, ptr " << res
          << "\n  " << list << " = alloca { ptr, i64 }\n"
          << "  store { ptr, i64 } zeroinitializer, ptr " << list << "\n  "
          << status
          << " = call i32 @zeno_stage0_fs_read_dir({ ptr, i64 } %arg0, ptr "
          << list << ")\n  " << ok << " = icmp eq i32 " << status
          << ", 0\n  br i1 " << ok
          << ", label %zos_rd_ok, label %zos_rd_err\nzos_rd_ok:\n  " << vec
          << " = alloca " << vecLlvm << "\n  %zos_rdinit = call i32 "
             "@zeno_stage0_vector_init_default(ptr "
          << vec << ", i64 " << llvmSizeOfExpr(entryLlvm)
          << ", i64 " << llvmAlignOfExpr(entryLlvm) << ")\n";
      const std::string entries = tmp();
      const std::string count = tmp();
      out << "  " << entries << " = load ptr, ptr " << list << "\n  " << count
          << " = getelementptr inbounds { ptr, i64 }, ptr " << list
          << ", i32 0, i32 1\n  %zos_rdcnt = load i64, ptr " << count
          << "\n  br label %zos_rd_loop\nzos_rd_loop:\n";
      const std::string index = tmp();
      out << "  " << index
          << " = phi i64 [ 0, %zos_rd_ok ], [ %zos_rd_next, %zos_rd_body ]\n"
          << "  %zos_rdcond = icmp ult i64 " << index
          << ", %zos_rdcnt\n  br i1 %zos_rdcond, label %zos_rd_body, label "
             "%zos_rd_done\nzos_rd_body:\n";
      const std::string offset = tmp();
      const std::string ce = tmp();
      const std::string de = tmp();
      const std::string nameField = tmp();
      const std::string cName = tmp();
      const std::string cNameLenPtr = tmp();
      const std::string cNameLen = tmp();
      const std::string pathField = tmp();
      const std::string pathStrField = tmp();
      const std::string cPathPtr = tmp();
      const std::string cPath = tmp();
      const std::string cPathLenPtr = tmp();
      const std::string cPathLen = tmp();
      const std::string kindField = tmp();
      const std::string kindPtr = tmp();
      const std::string kind = tmp();
      const std::string nextIndex = tmp();
      out << "  " << de << " = alloca " << entryLlvm << "\n  store "
          << entryLlvm << " zeroinitializer, ptr " << de << "\n  " << offset
          << " = mul i64 " << index << ", 56\n  " << ce
          << " = getelementptr inbounds i8, ptr " << entries << ", i64 "
          << offset << "\n  " << nameField << " = getelementptr inbounds "
          << entryLlvm << ", ptr " << de << ", i32 0, i32 0\n  " << cName
          << " = load ptr, ptr " << ce << "\n  " << cNameLenPtr
          << " = getelementptr inbounds i8, ptr " << ce
          << ", i64 8\n  " << cNameLen << " = load i64, ptr " << cNameLenPtr
          << "\n  %zos_rdninit = call i32 "
             "@zeno_stage0_string_buffer_init_default(ptr "
          << nameField << ")\n  %zos_rdnpush = call i32 "
             "@zeno_stage0_string_buffer_push(ptr "
          << nameField << ", ptr " << cName << ", i64 " << cNameLen
          << ")\n  " << pathField << " = getelementptr inbounds " << entryLlvm
          << ", ptr " << de << ", i32 0, i32 1\n  " << pathStrField
          << " = getelementptr inbounds " << pathLlvm << ", ptr " << pathField
          << ", i32 0, i32 0\n  " << cPathPtr
          << " = getelementptr inbounds i8, ptr " << ce
          << ", i64 24\n  " << cPath << " = load ptr, ptr " << cPathPtr << "\n  "
          << cPathLenPtr << " = getelementptr inbounds i8, ptr " << ce
          << ", i64 32\n  " << cPathLen << " = load i64, ptr " << cPathLenPtr
          << "\n  %zos_rdpinit = call i32 "
             "@zeno_stage0_string_buffer_init_default(ptr "
          << pathStrField << ")\n  %zos_rdppush = call i32 "
             "@zeno_stage0_string_buffer_push(ptr "
          << pathStrField << ", ptr " << cPath << ", i64 " << cPathLen
          << ")\n  " << kindField << " = getelementptr inbounds " << entryLlvm
          << ", ptr " << de << ", i32 0, i32 2\n  " << kindPtr
          << " = getelementptr inbounds i8, ptr " << ce << ", i64 48\n  "
          << kind << " = load i32, ptr " << kindPtr << "\n  store i32 " << kind
          << ", ptr " << kindField
          << "\n  %zos_rdpush = call i32 @zeno_stage0_vector_push(ptr " << vec
          << ", ptr " << de << ")\n  %zos_rd_next = add i64 " << index
          << ", 1\n  br label %zos_rd_loop\nzos_rd_done:\n  call void "
             "@zeno_stage0_fs_dir_list_free(ptr "
          << list << ")\n";
      const std::string vecVal = tmp();
      const std::string tagPtr = tmp();
      const std::string okPtr = tmp();
      out << "  " << vecVal << " = load " << vecLlvm << ", ptr " << vec
          << "\n  " << tagPtr << " = getelementptr inbounds " << resultLlvm
          << ", ptr " << res << ", i32 0, i32 0\n  store i1 true, ptr "
          << tagPtr << "\n  " << okPtr << " = getelementptr inbounds "
          << resultLlvm << ", ptr " << res << ", i32 0, i32 1\n  store "
          << vecLlvm << ' ' << vecVal << ", ptr " << okPtr
          << "\n  br label %zos_rd_done_all\nzos_rd_err:\n";
      const std::string errVal = errorValue(status, errorLlvm);
      const std::string errPtr = tmp();
      out << "  call void @zeno_stage0_fs_dir_list_free(ptr " << list << ")\n  "
          << errPtr << " = getelementptr inbounds " << resultLlvm << ", ptr "
          << res << ", i32 0, i32 2\n  store " << errorLlvm << ' ' << errVal
          << ", ptr " << errPtr
          << "\n  br label %zos_rd_done_all\nzos_rd_done_all:\n";
      const std::string loaded = tmp();
      out << "  " << loaded << " = load " << resultLlvm << ", ptr " << res
          << "\n  ret " << resultLlvm << ' ' << loaded << "\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (matches("env", "args")) {
      if (!function.parameters.empty() || !isVectorType(function.returnType))
        return false;
      const auto typeArgs = namedTypeArguments(function.returnType);
      if (typeArgs.empty())
        return false;
      const HirTypeId elementType = typeArgs[0];
      const std::string stringLlvm = llvmType(elementType, function.span);
      ensureDeclaration("@zeno_stage0_env_argc",
                        "declare i64 @zeno_stage0_env_argc()");
      ensureDeclaration("@zeno_stage0_env_argv_at",
                        "declare i32 @zeno_stage0_env_argv_at(i64, ptr)");
      ensureDeclaration(
          "@zeno_stage0_string_buffer_init_default",
          "declare i32 @zeno_stage0_string_buffer_init_default(ptr)");
      ensureDeclaration(
          "@zeno_stage0_string_buffer_push",
          "declare i32 @zeno_stage0_string_buffer_push(ptr, ptr, i64)");
      ensureDeclaration("@zeno_stage0_vector_init_default",
                        "declare i32 @zeno_stage0_vector_init_default(ptr, "
                        "i64, i64)");
      ensureDeclaration("@zeno_stage0_vector_push",
                        "declare i32 @zeno_stage0_vector_push(ptr, ptr)");
      const std::string vec = tmp();
      const std::string argc = tmp();
      out << shimDefinitionPrefix(function) << functionSignature(function, true)
          << " {\nentry:\n  " << vec << " = alloca " << kVectorLlvm << "\n"
          << "  %zos_vinit = call i32 @zeno_stage0_vector_init_default(ptr "
          << vec << ", i64 " << llvmSizeOfExpr(stringLlvm)
          << ", i64 " << llvmAlignOfExpr(stringLlvm) << ")\n  "
          << argc << " = call i64 @zeno_stage0_env_argc()\n  br label "
             "%zos_args_loop\nzos_args_loop:\n";
      const std::string index = tmp();
      out << "  " << index
          << " = phi i64 [ 0, %entry ], [ %zos_args_next, %zos_args_body ]\n"
          << "  %zos_args_cond = icmp ult i64 " << index << ", " << argc
          << "\n  br i1 %zos_args_cond, label %zos_args_body, label "
             "%zos_args_done\nzos_args_body:\n";
      const std::string bytesSlot = tmp();
      const std::string status = tmp();
      const std::string data = tmp();
      const std::string lengthPtr = tmp();
      const std::string length = tmp();
      const std::string strSlot = tmp();
      out << "  " << bytesSlot << " = alloca { ptr, i64 }\n"
          << "  store { ptr, i64 } zeroinitializer, ptr " << bytesSlot << "\n  "
          << status << " = call i32 @zeno_stage0_env_argv_at(i64 " << index
          << ", ptr " << bytesSlot << ")\n  " << data
          << " = load ptr, ptr " << bytesSlot << "\n  " << lengthPtr
          << " = getelementptr inbounds { ptr, i64 }, ptr " << bytesSlot
          << ", i32 0, i32 1\n  " << length << " = load i64, ptr " << lengthPtr
          << "\n  " << strSlot
          << " = alloca " << stringLlvm << "\n  %zos_ainit = call i32 "
             "@zeno_stage0_string_buffer_init_default(ptr "
          << strSlot << ")\n  %zos_apush = call i32 "
             "@zeno_stage0_string_buffer_push(ptr "
          << strSlot << ", ptr " << data << ", i64 " << length
          << ")\n  %zos_vpush = call i32 @zeno_stage0_vector_push(ptr " << vec
          << ", ptr " << strSlot << ")\n  %zos_args_next = add i64 " << index
          << ", 1\n  br label %zos_args_loop\nzos_args_done:\n";
      out << "  %zos_args_loaded = load " << kVectorLlvm << ", ptr " << vec
          << "\n  ret " << kVectorLlvm << " %zos_args_loaded\n}\n\n";
      (void)status;
      functions_ << out.str();
      return true;
    }
    if (matches("env", "var")) {
      if (function.parameters.size() != 1 ||
          parameterLlvmType(function, 0) != "{ ptr, i64 }")
        return false;
      if (taggedEnumKind(function.returnType) != TaggedEnumKind::Option)
        return false;
      const auto payloads =
          taggedPayloadTypes(function.returnType, TaggedEnumKind::Option);
      if (!payloads.first)
        return false;
      const std::string optionLlvm =
          llvmType(function.returnType, function.span);
      const std::string stringLlvm = llvmType(*payloads.first, function.span);
      ensureDeclaration(
          "@zeno_stage0_env_get_var",
          "declare i32 @zeno_stage0_env_get_var({ ptr, i64 }, ptr, ptr)");
      ensureDeclaration(
          "@zeno_stage0_host_buffer_free",
          "declare void @zeno_stage0_host_buffer_free(ptr)");
      ensureDeclaration(
          "@zeno_stage0_string_buffer_init_default",
          "declare i32 @zeno_stage0_string_buffer_init_default(ptr)");
      ensureDeclaration(
          "@zeno_stage0_string_buffer_push",
          "declare i32 @zeno_stage0_string_buffer_push(ptr, ptr, i64)");
      const std::string host = tmp();
      const std::string found = tmp();
      const std::string status = tmp();
      const std::string statusOk = tmp();
      const std::string foundValue = tmp();
      const std::string foundFlag = tmp();
      const std::string both = tmp();
      out << shimDefinitionPrefix(function) << functionSignature(function, true)
          << " {\nentry:\n  " << host
          << " = alloca { ptr, i64, i64 }\n  store { ptr, i64, i64 } "
             "zeroinitializer, ptr "
          << host << "\n  " << found << " = alloca i32\n  store i32 0, ptr "
          << found << "\n  " << status
          << " = call i32 @zeno_stage0_env_get_var({ ptr, i64 } %arg0, ptr "
          << host << ", ptr " << found << ")\n  " << foundValue
          << " = load i32, ptr " << found << "\n  " << statusOk
          << " = icmp eq i32 " << status << ", 0\n  " << foundFlag
          << " = icmp ne i32 " << foundValue << ", 0\n  " << both
          << " = and i1 " << statusOk << ", " << foundFlag << "\n  br i1 "
          << both
          << ", label %zos_var_some, label %zos_var_none\nzos_var_some:\n";
      const std::string data = tmp();
      const std::string lenSlot = tmp();
      const std::string length = tmp();
      const std::string strSlot = tmp();
      const std::string strVal = tmp();
      const std::string o0 = tmp();
      const std::string o1 = tmp();
      out << "  " << data << " = load ptr, ptr " << host << "\n  " << lenSlot
          << " = getelementptr inbounds { ptr, i64, i64 }, ptr " << host
          << ", i32 0, i32 1\n  " << length << " = load i64, ptr " << lenSlot
          << "\n  " << strSlot << " = alloca " << stringLlvm << "\n"
          << "  %zos_vinit = call i32 "
             "@zeno_stage0_string_buffer_init_default(ptr "
          << strSlot << ")\n  %zos_vpush = call i32 "
             "@zeno_stage0_string_buffer_push(ptr "
          << strSlot << ", ptr " << data << ", i64 " << length << ")\n  "
          << strVal << " = load " << stringLlvm << ", ptr " << strSlot
          << "\n  call void @zeno_stage0_host_buffer_free(ptr " << host
          << ")\n  " << o0 << " = insertvalue " << optionLlvm
          << " zeroinitializer, i1 true, 0\n  " << o1
          << " = insertvalue " << optionLlvm << ' ' << o0 << ", "
          << stringLlvm << ' ' << strVal << ", 1\n  ret " << optionLlvm << ' '
          << o1 << "\nzos_var_none:\n"
          << "  call void @zeno_stage0_host_buffer_free(ptr " << host << ")\n"
          << "  ret " << optionLlvm << " zeroinitializer\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (matches("env", "currentDir")) {
      if (!function.parameters.empty())
        return false;
      if (taggedEnumKind(function.returnType) != TaggedEnumKind::Result)
        return false;
      const auto payloads =
          taggedPayloadTypes(function.returnType, TaggedEnumKind::Result);
      if (!payloads.first || !payloads.second)
        return false;
      const std::string resultLlvm =
          llvmType(function.returnType, function.span);
      const std::string pathLlvm = llvmType(*payloads.first, function.span);
      const std::string errorLlvm = llvmType(*payloads.second, function.span);
      ensureDeclaration(
          "@zeno_stage0_env_current_dir",
          "declare i32 @zeno_stage0_env_current_dir(ptr)");
      ensureDeclaration(
          "@zeno_stage0_host_buffer_free",
          "declare void @zeno_stage0_host_buffer_free(ptr)");
      ensureDeclaration(
          "@zeno_stage0_string_buffer_init_default",
          "declare i32 @zeno_stage0_string_buffer_init_default(ptr)");
      ensureDeclaration(
          "@zeno_stage0_string_buffer_push",
          "declare i32 @zeno_stage0_string_buffer_push(ptr, ptr, i64)");
      const std::string res = tmp();
      const std::string host = tmp();
      const std::string status = tmp();
      const std::string ok = tmp();
      out << shimDefinitionPrefix(function) << functionSignature(function, true)
          << " {\nentry:\n  " << res << " = alloca " << resultLlvm << "\n"
          << "  store " << resultLlvm << " zeroinitializer, ptr " << res
          << "\n  " << host
          << " = alloca { ptr, i64, i64 }\n  store { ptr, i64, i64 } "
             "zeroinitializer, ptr "
          << host << "\n  " << status
          << " = call i32 @zeno_stage0_env_current_dir(ptr " << host << ")\n  "
          << ok << " = icmp eq i32 " << status
          << ", 0\n  br i1 " << ok
          << ", label %zos_cwd_ok, label %zos_cwd_err\nzos_cwd_ok:\n";
      const std::string data = tmp();
      const std::string lenSlot = tmp();
      const std::string length = tmp();
      const std::string pathSlot = tmp();
      const std::string field = tmp();
      const std::string pathVal = tmp();
      const std::string tagPtr = tmp();
      const std::string okPtr = tmp();
      out << "  " << data << " = load ptr, ptr " << host << "\n  " << lenSlot
          << " = getelementptr inbounds { ptr, i64, i64 }, ptr " << host
          << ", i32 0, i32 1\n  " << length << " = load i64, ptr " << lenSlot
          << "\n  " << pathSlot << " = alloca " << pathLlvm
          << "\n  store " << pathLlvm << " zeroinitializer, ptr " << pathSlot
          << "\n  " << field << " = getelementptr inbounds " << pathLlvm
          << ", ptr " << pathSlot
          << ", i32 0, i32 0\n  %zos_cinit = call i32 "
             "@zeno_stage0_string_buffer_init_default(ptr "
          << field << ")\n  %zos_cpush = call i32 "
             "@zeno_stage0_string_buffer_push(ptr "
          << field << ", ptr " << data << ", i64 " << length << ")\n  "
          << pathVal << " = load " << pathLlvm << ", ptr " << pathSlot
          << "\n  call void @zeno_stage0_host_buffer_free(ptr " << host
          << ")\n  " << tagPtr << " = getelementptr inbounds " << resultLlvm
          << ", ptr " << res << ", i32 0, i32 0\n  store i1 true, ptr "
          << tagPtr << "\n  " << okPtr << " = getelementptr inbounds "
          << resultLlvm << ", ptr " << res << ", i32 0, i32 1\n  store "
          << pathLlvm << ' ' << pathVal << ", ptr " << okPtr
          << "\n  br label %zos_cwd_done\nzos_cwd_err:\n";
      const std::string errVal = errorValue(status, errorLlvm);
      const std::string errPtr = tmp();
      out << "  call void @zeno_stage0_host_buffer_free(ptr " << host << ")\n  "
          << errPtr << " = getelementptr inbounds " << resultLlvm << ", ptr "
          << res << ", i32 0, i32 2\n  store " << errorLlvm << ' ' << errVal
          << ", ptr " << errPtr
          << "\n  br label %zos_cwd_done\nzos_cwd_done:\n";
      const std::string loaded = tmp();
      out << "  " << loaded << " = load " << resultLlvm << ", ptr " << res
          << "\n  ret " << resultLlvm << ' ' << loaded << "\n}\n\n";
      functions_ << out.str();
      return true;
    }
    const bool commandNew =
        name == "Command.new" || name.ends_with(".Command.new");
    const bool commandArg =
        name == "Command.arg" || name.ends_with(".Command.arg");
    const bool commandOutput =
        name == "Command.output" || name.ends_with(".Command.output");
    if (commandNew) {
      if (function.parameters.size() != 1 ||
          parameterLlvmType(function, 0) != "{ ptr, i64 }" ||
          !isCommandType(function.returnType))
        return false;
      const std::string resultLlvm =
          llvmType(function.returnType, function.span);
      ensureDeclaration(
          "@zeno_stage0_allocator_allocate",
          "declare ptr @zeno_stage0_allocator_allocate(i64, i64)");
      ensureDeclaration("@zeno_stage0_vector_init_default",
                        "declare i32 @zeno_stage0_vector_init_default(ptr, "
                        "i64, i64)");
      ensureDeclaration(
          "@llvm.memcpy.p0.p0.i64",
          "declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1 immarg)");
      const std::string state = tmp();
      const std::string data = tmp();
      const std::string length = tmp();
      const std::string isZero = tmp();
      const std::string allocSize = tmp();
      const std::string buffer = tmp();
      const std::string hasBytes = tmp();
      const std::string programField = tmp();
      const std::string text0 = tmp();
      const std::string text1 = tmp();
      const std::string argsField = tmp();
      const std::string result0 = tmp();
      out << shimDefinitionPrefix(function) << functionSignature(function, true)
          << " {\nentry:\n  " << state
          << " = call ptr @zeno_stage0_allocator_allocate(i64 88, i64 8)\n  "
             "store "
          << kCommandStateLlvm << " zeroinitializer, ptr " << state << "\n  "
          << data << " = extractvalue { ptr, i64 } %arg0, 0\n  " << length
          << " = extractvalue { ptr, i64 } %arg0, 1\n  " << isZero
          << " = icmp eq i64 " << length << ", 0\n  " << allocSize
          << " = select i1 " << isZero << ", i64 1, i64 " << length << "\n  "
          << buffer
          << " = call ptr @zeno_stage0_allocator_allocate(i64 " << allocSize
          << ", i64 1)\n  " << hasBytes << " = icmp ugt i64 " << length
          << ", 0\n  br i1 " << hasBytes
          << ", label %zcmd_new_copy, label %zcmd_new_nocopy\n"
          << "zcmd_new_copy:\n"
          << "  call void @llvm.memcpy.p0.p0.i64(ptr " << buffer << ", ptr "
          << data << ", i64 " << length << ", i1 false)\n"
          << "  br label %zcmd_new_nocopy\n"
          << "zcmd_new_nocopy:\n"
          << "  " << programField << " = getelementptr inbounds "
          << kCommandStateLlvm << ", ptr " << state
          << ", i32 0, i32 0\n  " << text0
          << " = insertvalue { ptr, i64 } zeroinitializer, ptr " << buffer
          << ", 0\n  " << text1 << " = insertvalue { ptr, i64 } " << text0
          << ", i64 " << length << ", 1\n  store { ptr, i64 } " << text1
          << ", ptr " << programField << "\n  " << argsField
          << " = getelementptr inbounds " << kCommandStateLlvm << ", ptr "
          << state << ", i32 0, i32 1\n  %zcmd_new_init = call i32 "
             "@zeno_stage0_vector_init_default(ptr "
          << argsField << ", i64 16, i64 8)\n  " << result0
          << " = insertvalue " << resultLlvm << " zeroinitializer, ptr "
          << state << ", 0\n  ret " << resultLlvm << ' ' << result0
          << "\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (commandArg) {
      if (function.parameters.size() != 2 ||
          !isCommandType(function.parameters[0].type) ||
          parameterLlvmType(function, 1) != "{ ptr, i64 }")
        return false;
      const std::string receiverType = parameterLlvmType(function, 0);
      if (receiverType != "ptr" && receiverType != kCommandLlvm &&
          !isCommandType(function.parameters[0].type))
        return false;
      out << shimDefinitionPrefix(function) << functionSignature(function, true)
          << " {\nentry:\n";
      std::string state;
      if (receiverType == "ptr") {
        const std::string slot = tmp();
        state = tmp();
        out << "  " << slot << " = getelementptr inbounds " << kCommandLlvm
            << ", ptr %arg0, i32 0, i32 0\n  " << state
            << " = load ptr, ptr " << slot << "\n";
      } else {
        state = tmp();
        out << "  " << state << " = extractvalue " << receiverType
            << " %arg0, 0\n";
      }
      ensureDeclaration(
          "@zeno_stage0_allocator_allocate",
          "declare ptr @zeno_stage0_allocator_allocate(i64, i64)");
      ensureDeclaration("@zeno_stage0_vector_push",
                        "declare i32 @zeno_stage0_vector_push(ptr, ptr)");
      ensureDeclaration(
          "@llvm.memcpy.p0.p0.i64",
          "declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1 immarg)");
      const std::string data = tmp();
      const std::string length = tmp();
      const std::string isZero = tmp();
      const std::string allocSize = tmp();
      const std::string buffer = tmp();
      const std::string hasBytes = tmp();
      const std::string argsField = tmp();
      const std::string text0 = tmp();
      const std::string text1 = tmp();
      const std::string spill = tmp();
      out << "  " << data << " = extractvalue { ptr, i64 } %arg1, 0\n  "
          << length << " = extractvalue { ptr, i64 } %arg1, 1\n  " << isZero
          << " = icmp eq i64 " << length << ", 0\n  " << allocSize
          << " = select i1 " << isZero << ", i64 1, i64 " << length << "\n  "
          << buffer
          << " = call ptr @zeno_stage0_allocator_allocate(i64 " << allocSize
          << ", i64 1)\n  " << hasBytes << " = icmp ugt i64 " << length
          << ", 0\n  br i1 " << hasBytes
          << ", label %zcmd_arg_copy, label %zcmd_arg_nocopy\n"
          << "zcmd_arg_copy:\n"
          << "  call void @llvm.memcpy.p0.p0.i64(ptr " << buffer << ", ptr "
          << data << ", i64 " << length << ", i1 false)\n"
          << "  br label %zcmd_arg_nocopy\n"
          << "zcmd_arg_nocopy:\n  " << argsField
          << " = getelementptr inbounds " << kCommandStateLlvm << ", ptr "
          << state << ", i32 0, i32 1\n  " << spill << " = alloca { ptr, i64 "
             "}\n  " << text0
          << " = insertvalue { ptr, i64 } zeroinitializer, ptr " << buffer
          << ", 0\n  " << text1 << " = insertvalue { ptr, i64 } " << text0
          << ", i64 " << length << ", 1\n  store { ptr, i64 } " << text1
          << ", ptr " << spill << "\n  %zcmd_arg_push = call i32 "
             "@zeno_stage0_vector_push(ptr "
          << argsField << ", ptr " << spill << ")\n  ret void\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (commandOutput) {
      if (function.parameters.size() != 1 ||
          !isCommandType(function.parameters[0].type))
        return false;
      if (taggedEnumKind(function.returnType) != TaggedEnumKind::Result)
        return false;
      const auto payloads =
          taggedPayloadTypes(function.returnType, TaggedEnumKind::Result);
      if (!payloads.first || !payloads.second)
        return false;
      const auto outputFields = structFieldTypes(*payloads.first);
      if (outputFields.size() < 3)
        return false;
      const auto exitFields = structFieldTypes(outputFields[0]);
      if (exitFields.size() < 2)
        return false;
      const std::string resultLlvm =
          llvmType(function.returnType, function.span);
      const std::string outputLlvm =
          llvmType(*payloads.first, function.span);
      const std::string errorLlvm = llvmType(*payloads.second, function.span);
      const std::string exitLlvm = llvmType(outputFields[0], function.span);
      const std::string optionLlvm = llvmType(exitFields[1], function.span);
      constexpr std::string_view commandLayout =
          "{ i32, i32, { ptr, i64 }, ptr, i64, { ptr, i64 }, ptr, i64, i32, "
          "i32 }";
      constexpr std::string_view procResultLayout =
          "{ i32, i32, i32, i32, { ptr, i64, i64 }, { ptr, i64, i64 } }";
      ensureDeclaration("@zeno_stage0_proc_run",
                        "declare i32 @zeno_stage0_proc_run(ptr, ptr)");
      ensureDeclaration("@zeno_stage0_proc_result_free",
                        "declare void @zeno_stage0_proc_result_free(ptr)");
      ensureDeclaration("@zeno_stage0_vector_init_default",
                        "declare i32 @zeno_stage0_vector_init_default(ptr, "
                        "i64, i64)");
      ensureDeclaration("@zeno_stage0_vector_reserve",
                        "declare i32 @zeno_stage0_vector_reserve(ptr, i64)");
      ensureDeclaration("@zeno_stage0_vector_drop",
                        "declare void @zeno_stage0_vector_drop(ptr)");
      ensureDeclaration(
          "@zeno_stage0_allocator_deallocate",
          "declare void @zeno_stage0_allocator_deallocate(ptr, i64, i64)");
      ensureDeclaration(
          "@llvm.memcpy.p0.p0.i64",
          "declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1 immarg)");
      const std::string receiverType = parameterLlvmType(function, 0);
      if (receiverType != "ptr" && receiverType != kCommandLlvm &&
          !isCommandType(function.parameters[0].type))
        return false;
      out << shimDefinitionPrefix(function) << functionSignature(function, true)
          << " {\nentry:\n";
      std::string state;
      if (receiverType == "ptr") {
        const std::string slot = tmp();
        state = tmp();
        out << "  " << slot << " = getelementptr inbounds " << kCommandLlvm
            << ", ptr %arg0, i32 0, i32 0\n  " << state
            << " = load ptr, ptr " << slot << "\n";
      } else {
        state = tmp();
        out << "  " << state << " = extractvalue " << receiverType
            << " %arg0, 0\n";
      }
      const std::string res = tmp();
      const std::string cmd = tmp();
      const std::string resultC = tmp();
      const std::string status = tmp();
      const std::string ok = tmp();
      const std::string programField = tmp();
      const std::string stateProgram = tmp();
      const std::string program = tmp();
      const std::string argsField = tmp();
      const std::string stateArgs = tmp();
      const std::string argsData = tmp();
      const std::string argsLenPtr = tmp();
      const std::string argsLen = tmp();
      const std::string captureField = tmp();
      out << "  " << res << " = alloca " << resultLlvm << "\n"
          << "  store " << resultLlvm << " zeroinitializer, ptr " << res
          << "\n  " << cmd << " = alloca " << commandLayout << "\n  store "
          << commandLayout << " zeroinitializer, ptr " << cmd
          << "\n  %zcmd_abi = getelementptr inbounds " << commandLayout
          << ", ptr " << cmd
          << ", i32 0, i32 0\n  store i32 1, ptr %zcmd_abi\n  " << programField
          << " = getelementptr inbounds " << commandLayout << ", ptr " << cmd
          << ", i32 0, i32 2\n  " << stateProgram
          << " = getelementptr inbounds " << kCommandStateLlvm << ", ptr "
          << state << ", i32 0, i32 0\n  " << program << " = load { ptr, i64 }, "
             "ptr "
          << stateProgram << "\n  store { ptr, i64 } " << program << ", ptr "
          << programField << "\n  " << argsField
          << " = getelementptr inbounds " << commandLayout << ", ptr " << cmd
          << ", i32 0, i32 3\n  " << stateArgs
          << " = getelementptr inbounds " << kCommandStateLlvm << ", ptr "
          << state << ", i32 0, i32 1\n  " << argsData
          << " = load ptr, ptr " << stateArgs << "\n  " << argsLenPtr
          << " = getelementptr inbounds " << kVectorLlvm << ", ptr " << stateArgs
          << ", i32 0, i32 1\n  " << argsLen << " = load i64, ptr " << argsLenPtr
          << "\n  store ptr " << argsData << ", ptr " << argsField << "\n  "
             "%zcmd_argc = getelementptr inbounds "
          << commandLayout << ", ptr " << cmd
          << ", i32 0, i32 4\n  store i64 " << argsLen
          << ", ptr %zcmd_argc\n  " << captureField
          << " = getelementptr inbounds " << commandLayout << ", ptr " << cmd
          << ", i32 0, i32 8\n  store i32 1, ptr " << captureField << "\n  "
          << resultC << " = alloca " << procResultLayout << "\n  store "
          << procResultLayout << " zeroinitializer, ptr " << resultC << "\n  "
          << status << " = call i32 @zeno_stage0_proc_run(ptr " << cmd
          << ", ptr " << resultC << ")\n  " << ok << " = icmp eq i32 " << status
          << ", 0\n  br i1 " << ok
          << ", label %zos_cmd_ok, label %zos_cmd_err\nzos_cmd_ok:\n";
      const std::string outSlot = tmp();
      out << "  " << outSlot << " = alloca " << outputLlvm << "\n  store "
          << outputLlvm << " zeroinitializer, ptr " << outSlot << "\n";
      const std::string statusField = tmp();
      const std::string codePtr = tmp();
      const std::string exitCode = tmp();
      const std::string hasPtr = tmp();
      const std::string hasSignal = tmp();
      const std::string sigPtr = tmp();
      const std::string signalNo = tmp();
      const std::string hasBool = tmp();
      const std::string opt0 = tmp();
      const std::string opt1 = tmp();
      const std::string optField = tmp();
      out << "  " << statusField << " = getelementptr inbounds " << outputLlvm
          << ", ptr " << outSlot << ", i32 0, i32 0\n  " << codePtr
          << " = getelementptr inbounds " << procResultLayout << ", ptr "
          << resultC << ", i32 0, i32 0\n  " << exitCode << " = load i32, ptr "
          << codePtr << "\n  store i32 " << exitCode << ", ptr " << statusField
          << "\n  " << hasPtr << " = getelementptr inbounds "
          << procResultLayout << ", ptr " << resultC
          << ", i32 0, i32 1\n  " << hasSignal << " = load i32, ptr " << hasPtr
          << "\n  " << sigPtr << " = getelementptr inbounds "
          << procResultLayout << ", ptr " << resultC
          << ", i32 0, i32 2\n  " << signalNo << " = load i32, ptr " << sigPtr
          << "\n  " << hasBool << " = icmp ne i32 " << hasSignal
          << ", 0\n  " << opt0 << " = insertvalue " << optionLlvm
          << " zeroinitializer, i1 " << hasBool << ", 0\n  " << opt1
          << " = insertvalue " << optionLlvm << ' ' << opt0 << ", i32 "
          << signalNo << ", 1\n  " << optField
          << " = getelementptr inbounds " << exitLlvm << ", ptr " << statusField
          << ", i32 0, i32 1\n  store " << optionLlvm << ' ' << opt1
          << ", ptr " << optField << "\n";
      const auto buildBuffer = [&](int resultFieldIndex,
                                   const std::string &suffix) -> std::string {
        const std::string host = tmp();
        out << "  " << host << " = getelementptr inbounds " << procResultLayout
            << ", ptr " << resultC << ", i32 0, i32 " << resultFieldIndex
            << "\n";
        const std::string data = tmp();
        const std::string lenSlot = tmp();
        const std::string length = tmp();
        out << "  " << data << " = load ptr, ptr " << host << "\n  " << lenSlot
            << " = getelementptr inbounds { ptr, i64, i64 }, ptr " << host
            << ", i32 0, i32 1\n  " << length << " = load i64, ptr " << lenSlot
            << "\n";
        const std::string vec = tmp();
        out << "  " << vec << " = alloca " << kVectorLlvm
            << "\n  %zos_cpbinit_" << suffix
            << " = call i32 @zeno_stage0_vector_init_default(ptr " << vec
            << ", i64 1, i64 1)\n  %zos_cpbres_" << suffix
            << " = call i32 @zeno_stage0_vector_reserve(ptr " << vec
            << ", i64 " << length << ")\n";
        const std::string hasBytes = tmp();
        const std::string copyLabel = "zos_cpbcopy_" + suffix;
        const std::string doneLabel = "zos_cpbdone_" + suffix;
        out << "  " << hasBytes << " = icmp ugt i64 " << length
            << ", 0\n  br i1 " << hasBytes << ", label %" << copyLabel
            << ", label %" << doneLabel << "\n"
            << copyLabel << ":\n";
        const std::string destSlot = tmp();
        const std::string dest = tmp();
        out << "  " << destSlot << " = getelementptr inbounds " << kVectorLlvm
            << ", ptr " << vec << ", i32 0, i32 0\n  " << dest
            << " = load ptr, ptr " << destSlot
            << "\n  call void @llvm.memcpy.p0.p0.i64(ptr " << dest
            << ", ptr " << data << ", i64 " << length
            << ", i1 false)\n  br label %" << doneLabel << "\n" << doneLabel
            << ":\n";
        const std::string vecLenSlot = tmp();
        const std::string value = tmp();
        out << "  " << vecLenSlot << " = getelementptr inbounds " << kVectorLlvm
            << ", ptr " << vec << ", i32 0, i32 1\n  store i64 " << length
            << ", ptr " << vecLenSlot << "\n  " << value << " = load "
            << kVectorLlvm << ", ptr " << vec << "\n";
        return value;
      };
      const std::string stdoutValue = buildBuffer(4, "out");
      const std::string stderrValue = buildBuffer(5, "err");
      const std::string stdoutField = tmp();
      const std::string stderrField = tmp();
      out << "  " << stdoutField << " = getelementptr inbounds " << outputLlvm
          << ", ptr " << outSlot
          << ", i32 0, i32 1\n  store " << kVectorLlvm << ' ' << stdoutValue
          << ", ptr " << stdoutField << "\n  " << stderrField
          << " = getelementptr inbounds " << outputLlvm << ", ptr " << outSlot
          << ", i32 0, i32 2\n  store " << kVectorLlvm << ' ' << stderrValue
          << ", ptr " << stderrField << "\n";
      const std::string outputValue = tmp();
      const std::string tagPtr = tmp();
      const std::string okPtr = tmp();
      out << "  " << outputValue << " = load " << outputLlvm << ", ptr "
          << outSlot << "\n  " << tagPtr << " = getelementptr inbounds "
          << resultLlvm << ", ptr " << res << ", i32 0, i32 0\n  store i1 true, "
             "ptr "
          << tagPtr << "\n  " << okPtr << " = getelementptr inbounds "
          << resultLlvm << ", ptr " << res << ", i32 0, i32 1\n  store "
          << outputLlvm << ' ' << outputValue << ", ptr " << okPtr
          << "\n  br label %zos_cmd_done\nzos_cmd_err:\n";
      std::string procCode = tmp();
      out << "  " << procCode << " = add i32 0, 4\n";
      const auto mapProc = [&](int from, int to) {
        const std::string cmp = tmp();
        const std::string sel = tmp();
        out << "  " << cmp << " = icmp eq i32 " << status << ", " << from
            << "\n  " << sel << " = select i1 " << cmp << ", i32 " << to
            << ", i32 " << procCode << "\n";
        procCode = sel;
      };
      mapProc(2, 0);
      mapProc(3, 1);
      mapProc(9, 2);
      mapProc(10, 3);
      std::string procError = procCode;
      if (errorLlvm.starts_with("%type.")) {
        procError = tmp();
        out << "  " << procError << " = insertvalue " << errorLlvm
            << " zeroinitializer, i32 " << procCode << ", 0\n";
      }
      const std::string errPtr = tmp();
      out << "  " << errPtr << " = getelementptr inbounds " << resultLlvm
          << ", ptr " << res << ", i32 0, i32 2\n  store " << errorLlvm << ' '
          << procError << ", ptr " << errPtr
          << "\n  br label %zos_cmd_done\nzos_cmd_done:\n"
          << "  call void @zeno_stage0_proc_result_free(ptr " << resultC
          << ")\n";
      const std::string argsDataCleanup = tmp();
      const std::string argsLenCleanup = tmp();
      const std::string cleanIdx = tmp();
      const std::string cleanCond = tmp();
      const std::string cleanNext = tmp();
      out << "  " << argsDataCleanup << " = load ptr, ptr " << stateArgs
          << "\n  " << argsLenCleanup << " = load i64, ptr " << argsLenPtr
          << "\n  br label %zos_cmd_clean_loop\n"
          << "zos_cmd_clean_loop:\n  " << cleanIdx
          << " = phi i64 [ 0, %zos_cmd_done ], [ " << cleanNext
          << ", %zos_cmd_clean_body ]\n  " << cleanCond
          << " = icmp ult i64 " << cleanIdx << ", " << argsLenCleanup
          << "\n  br i1 " << cleanCond
          << ", label %zos_cmd_clean_body, label %zos_cmd_clean_after\n"
          << "zos_cmd_clean_body:\n";
      const std::string elemPtr = tmp();
      const std::string elemData = tmp();
      const std::string elemLenPtr = tmp();
      const std::string elemLen = tmp();
      const std::string elemZero = tmp();
      const std::string elemAllocSize = tmp();
      out << "  " << elemPtr << " = getelementptr inbounds { ptr, i64 }, ptr "
          << argsDataCleanup << ", i64 " << cleanIdx << "\n  " << elemData
          << " = load ptr, ptr " << elemPtr << "\n  " << elemLenPtr
          << " = getelementptr inbounds { ptr, i64 }, ptr " << elemPtr
          << ", i32 0, i32 1\n  " << elemLen << " = load i64, ptr " << elemLenPtr
          << "\n  " << elemZero << " = icmp eq i64 " << elemLen << ", 0\n  "
          << elemAllocSize << " = select i1 " << elemZero << ", i64 1, i64 "
          << elemLen << "\n  call void @zeno_stage0_allocator_deallocate(ptr "
          << elemData << ", i64 " << elemAllocSize << ", i64 1)\n  " << cleanNext
          << " = add i64 " << cleanIdx
          << ", 1\n  br label %zos_cmd_clean_loop\n"
          << "zos_cmd_clean_after:\n"
          << "  call void @zeno_stage0_vector_drop(ptr " << stateArgs << ")\n";
      const std::string progData = tmp();
      const std::string progLenPtr = tmp();
      const std::string progLen = tmp();
      const std::string progZero = tmp();
      const std::string progAllocSize = tmp();
      out << "  " << progData << " = load ptr, ptr " << stateProgram << "\n  "
          << progLenPtr << " = getelementptr inbounds { ptr, i64 }, ptr "
          << stateProgram << ", i32 0, i32 1\n  " << progLen << " = load i64, "
             "ptr "
          << progLenPtr << "\n  " << progZero << " = icmp eq i64 " << progLen
          << ", 0\n  " << progAllocSize << " = select i1 " << progZero
          << ", i64 1, i64 " << progLen
          << "\n  call void @zeno_stage0_allocator_deallocate(ptr " << progData
          << ", i64 " << progAllocSize << ", i64 1)\n  call void "
             "@zeno_stage0_allocator_deallocate(ptr "
          << state << ", i64 88, i64 8)\n";
      const std::string loaded = tmp();
      out << "  " << loaded << " = load " << resultLlvm << ", ptr " << res
          << "\n  ret " << resultLlvm << ' ' << loaded << "\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (matches("process", "run")) {
      if (function.parameters.empty() ||
          parameterLlvmType(function, 0) != "{ ptr, i64 }")
        return false;
      if (taggedEnumKind(function.returnType) != TaggedEnumKind::Result)
        return false;
      const auto payloads =
          taggedPayloadTypes(function.returnType, TaggedEnumKind::Result);
      if (!payloads.first || !payloads.second)
        return false;
      const auto outputFields = structFieldTypes(*payloads.first);
      if (outputFields.size() < 3)
        return false;
      const auto exitFields = structFieldTypes(outputFields[0]);
      if (exitFields.size() < 2)
        return false;
      const std::string resultLlvm =
          llvmType(function.returnType, function.span);
      const std::string outputLlvm =
          llvmType(*payloads.first, function.span);
      const std::string errorLlvm = llvmType(*payloads.second, function.span);
      const std::string exitLlvm = llvmType(outputFields[0], function.span);
      const std::string optionLlvm = llvmType(exitFields[1], function.span);
      constexpr std::string_view commandLayout =
          "{ i32, i32, { ptr, i64 }, ptr, i64, { ptr, i64 }, ptr, i64, i32, "
          "i32 }";
      constexpr std::string_view procResultLayout =
          "{ i32, i32, i32, i32, { ptr, i64, i64 }, { ptr, i64, i64 } }";
      ensureDeclaration("@zeno_stage0_proc_run",
                        "declare i32 @zeno_stage0_proc_run(ptr, ptr)");
      ensureDeclaration("@zeno_stage0_proc_result_free",
                        "declare void @zeno_stage0_proc_result_free(ptr)");
      ensureDeclaration("@zeno_stage0_vector_init_default",
                        "declare i32 @zeno_stage0_vector_init_default(ptr, "
                        "i64, i64)");
      ensureDeclaration("@zeno_stage0_vector_reserve",
                        "declare i32 @zeno_stage0_vector_reserve(ptr, i64)");
      ensureDeclaration(
          "@llvm.memcpy.p0.p0.i64",
          "declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1 immarg)");
      const std::string res = tmp();
      const std::string cmd = tmp();
      const std::string resultC = tmp();
      const std::string status = tmp();
      const std::string ok = tmp();
      out << shimDefinitionPrefix(function) << functionSignature(function, true)
          << " {\nentry:\n  " << res << " = alloca " << resultLlvm << "\n"
          << "  store " << resultLlvm << " zeroinitializer, ptr " << res
          << "\n  " << cmd << " = alloca " << commandLayout
          << "\n  store " << commandLayout << " zeroinitializer, ptr " << cmd;
      const std::string abiField = tmp();
      out << "\n  " << abiField << " = getelementptr inbounds " << commandLayout
          << ", ptr " << cmd << ", i32 0, i32 0\n  store i32 1, ptr " << abiField
          << "\n";
      const std::string programField = tmp();
      out << "  " << programField << " = getelementptr inbounds "
          << commandLayout << ", ptr " << cmd << ", i32 0, i32 2\n  store "
          << "{ ptr, i64 } %arg0, ptr " << programField << "\n";
      if (function.parameters.size() >= 2 &&
          parameterLlvmType(function, 1) == "{ ptr, i64 }") {
        const HirTypeId param1Type = function.parameters[1].type;
        const auto role1 = builtinRoleOf(param1Type);
        const bool sliceArgs = role1 == HirBuiltinTypeRole::Slice ||
                               role1 == HirBuiltinTypeRole::MutSlice ||
                               std::holds_alternative<HirSliceType>(
                                   typeNode(resolveAliasType(param1Type),
                                            function.span)
                                       ->payload);
        if (sliceArgs) {
          const std::string data = tmp();
          const std::string length = tmp();
          const std::string argsField = tmp();
          const std::string countField = tmp();
          out << "  " << data << " = extractvalue { ptr, i64 } %arg1, 0\n  "
              << length << " = extractvalue { ptr, i64 } %arg1, 1\n  "
              << argsField << " = getelementptr inbounds " << commandLayout
              << ", ptr " << cmd << ", i32 0, i32 3\n  store ptr " << data
              << ", ptr " << argsField << "\n  " << countField
              << " = getelementptr inbounds " << commandLayout << ", ptr " << cmd
              << ", i32 0, i32 4\n  store i64 " << length << ", ptr "
              << countField << "\n";
          if (function.parameters.size() >= 3 &&
              parameterLlvmType(function, 2) == "{ ptr, i64 }") {
            const std::string cwdField = tmp();
            out << "  " << cwdField << " = getelementptr inbounds "
                << commandLayout << ", ptr " << cmd
                << ", i32 0, i32 5\n  store { ptr, i64 } %arg2, ptr " << cwdField
                << "\n";
          }
        } else {
          const std::string cwdField = tmp();
          out << "  " << cwdField << " = getelementptr inbounds " << commandLayout
              << ", ptr " << cmd << ", i32 0, i32 5\n  store { ptr, i64 } %arg1, "
                 "ptr "
              << cwdField << "\n";
        }
      }
      const std::string captureField = tmp();
      out << "  " << captureField << " = getelementptr inbounds " << commandLayout
          << ", ptr " << cmd << ", i32 0, i32 8\n  store i32 1, ptr "
          << captureField << "\n  " << resultC << " = alloca "
          << procResultLayout << "\n  store " << procResultLayout
          << " zeroinitializer, ptr " << resultC << "\n  " << status
          << " = call i32 @zeno_stage0_proc_run(ptr " << cmd << ", ptr "
          << resultC << ")\n  " << ok << " = icmp eq i32 " << status
          << ", 0\n  br i1 " << ok
          << ", label %zos_run_ok, label %zos_run_err\nzos_run_ok:\n";
      const std::string outSlot = tmp();
      out << "  " << outSlot << " = alloca " << outputLlvm << "\n  store "
          << outputLlvm << " zeroinitializer, ptr " << outSlot << "\n";
      const std::string statusField = tmp();
      const std::string codePtr = tmp();
      const std::string exitCode = tmp();
      const std::string hasPtr = tmp();
      const std::string hasSignal = tmp();
      const std::string sigPtr = tmp();
      const std::string signalNo = tmp();
      const std::string hasBool = tmp();
      const std::string opt0 = tmp();
      const std::string opt1 = tmp();
      const std::string optField = tmp();
      out << "  " << statusField << " = getelementptr inbounds " << outputLlvm
          << ", ptr " << outSlot << ", i32 0, i32 0\n  " << codePtr
          << " = getelementptr inbounds " << procResultLayout << ", ptr "
          << resultC << ", i32 0, i32 0\n  " << exitCode << " = load i32, ptr "
          << codePtr << "\n  store i32 " << exitCode << ", ptr " << statusField
          << "\n  " << hasPtr << " = getelementptr inbounds "
          << procResultLayout << ", ptr " << resultC
          << ", i32 0, i32 1\n  " << hasSignal << " = load i32, ptr " << hasPtr
          << "\n  " << sigPtr << " = getelementptr inbounds "
          << procResultLayout << ", ptr " << resultC
          << ", i32 0, i32 2\n  " << signalNo << " = load i32, ptr " << sigPtr
          << "\n  " << hasBool << " = icmp ne i32 " << hasSignal
          << ", 0\n  " << opt0 << " = insertvalue " << optionLlvm
          << " zeroinitializer, i1 " << hasBool << ", 0\n  " << opt1
          << " = insertvalue " << optionLlvm << ' ' << opt0 << ", i32 "
          << signalNo << ", 1\n  " << optField
          << " = getelementptr inbounds " << exitLlvm << ", ptr " << statusField
          << ", i32 0, i32 1\n  store " << optionLlvm << ' ' << opt1
          << ", ptr " << optField << "\n";
      const auto buildBuffer = [&](int resultFieldIndex,
                                   const std::string &suffix) -> std::string {
        const std::string host = tmp();
        out << "  " << host << " = getelementptr inbounds " << procResultLayout
            << ", ptr " << resultC << ", i32 0, i32 " << resultFieldIndex
            << "\n";
        const std::string data = tmp();
        const std::string lenSlot = tmp();
        const std::string length = tmp();
        out << "  " << data << " = load ptr, ptr " << host << "\n  " << lenSlot
            << " = getelementptr inbounds { ptr, i64, i64 }, ptr " << host
            << ", i32 0, i32 1\n  " << length << " = load i64, ptr " << lenSlot
            << "\n";
        const std::string vec = tmp();
        out << "  " << vec << " = alloca " << kVectorLlvm
            << "\n  %zos_pbinit_" << suffix
            << " = call i32 @zeno_stage0_vector_init_default(ptr " << vec
            << ", i64 1, i64 1)\n  %zos_pbres_" << suffix
            << " = call i32 @zeno_stage0_vector_reserve(ptr " << vec
            << ", i64 " << length << ")\n";
        const std::string hasBytes = tmp();
        const std::string copyLabel = "zos_pbcopy_" + suffix;
        const std::string doneLabel = "zos_pbdone_" + suffix;
        out << "  " << hasBytes << " = icmp ugt i64 " << length
            << ", 0\n  br i1 " << hasBytes << ", label %" << copyLabel
            << ", label %" << doneLabel << "\n"
            << copyLabel << ":\n";
        const std::string destSlot = tmp();
        const std::string dest = tmp();
        out << "  " << destSlot << " = getelementptr inbounds " << kVectorLlvm
            << ", ptr " << vec << ", i32 0, i32 0\n  " << dest
            << " = load ptr, ptr " << destSlot
            << "\n  call void @llvm.memcpy.p0.p0.i64(ptr " << dest
            << ", ptr " << data << ", i64 " << length
            << ", i1 false)\n  br label %" << doneLabel << "\n" << doneLabel
            << ":\n";
        const std::string vecLenSlot = tmp();
        const std::string value = tmp();
        out << "  " << vecLenSlot << " = getelementptr inbounds " << kVectorLlvm
            << ", ptr " << vec << ", i32 0, i32 1\n  store i64 " << length
            << ", ptr " << vecLenSlot << "\n  " << value << " = load "
            << kVectorLlvm << ", ptr " << vec << "\n";
        return value;
      };
      const std::string stdoutValue = buildBuffer(4, "out");
      const std::string stderrValue = buildBuffer(5, "err");
      const std::string stdoutField = tmp();
      const std::string stderrField = tmp();
      out << "  " << stdoutField << " = getelementptr inbounds " << outputLlvm
          << ", ptr " << outSlot
          << ", i32 0, i32 1\n  store " << kVectorLlvm << ' ' << stdoutValue
          << ", ptr " << stdoutField << "\n  " << stderrField
          << " = getelementptr inbounds " << outputLlvm << ", ptr " << outSlot
          << ", i32 0, i32 2\n  store " << kVectorLlvm << ' ' << stderrValue
          << ", ptr " << stderrField << "\n"
          << "  call void @zeno_stage0_proc_result_free(ptr " << resultC
          << ")\n";
      const std::string outputValue = tmp();
      const std::string tagPtr = tmp();
      const std::string okPtr = tmp();
      out << "  " << outputValue << " = load " << outputLlvm << ", ptr "
          << outSlot << "\n  " << tagPtr << " = getelementptr inbounds "
          << resultLlvm << ", ptr " << res << ", i32 0, i32 0\n  store i1 true, "
             "ptr "
          << tagPtr << "\n  " << okPtr << " = getelementptr inbounds "
          << resultLlvm << ", ptr " << res << ", i32 0, i32 1\n  store "
          << outputLlvm << ' ' << outputValue << ", ptr " << okPtr
          << "\n  br label %zos_run_done\nzos_run_err:\n";
      std::string procCode = tmp();
      out << "  " << procCode << " = add i32 0, 4\n";
      const auto mapProc = [&](int from, int to) {
        const std::string cmp = tmp();
        const std::string sel = tmp();
        out << "  " << cmp << " = icmp eq i32 " << status << ", " << from
            << "\n  " << sel << " = select i1 " << cmp << ", i32 " << to
            << ", i32 " << procCode << "\n";
        procCode = sel;
      };
      mapProc(2, 0);
      mapProc(3, 1);
      mapProc(9, 2);
      mapProc(10, 3);
      std::string procError = procCode;
      if (errorLlvm.starts_with("%type.")) {
        procError = tmp();
        out << "  " << procError << " = insertvalue " << errorLlvm
            << " zeroinitializer, i32 " << procCode << ", 0\n";
      }
      const std::string errPtr = tmp();
      out << "  call void @zeno_stage0_proc_result_free(ptr " << resultC
          << ")\n  " << errPtr << " = getelementptr inbounds " << resultLlvm
          << ", ptr " << res << ", i32 0, i32 2\n  store " << errorLlvm << ' '
          << procError << ", ptr " << errPtr
          << "\n  br label %zos_run_done\nzos_run_done:\n";
      const std::string loaded = tmp();
      out << "  " << loaded << " = load " << resultLlvm << ", ptr " << res
          << "\n  ret " << resultLlvm << ' ' << loaded << "\n}\n\n";
      functions_ << out.str();
      return true;
    }
    if (matches("process", "exit")) {
      if (function.parameters.size() != 1)
        return false;
      ensureDeclaration("@zeno_stage0_proc_exit",
                        "declare void @zeno_stage0_proc_exit(i32)");
      const std::string paramType = parameterLlvmType(function, 0);
      std::string code = "%arg0";
      std::ostringstream full;
      full << shimDefinitionPrefix(function) << functionSignature(function, true)
           << " {\nentry:\n";
      if (paramType == "i64") {
        code = tmp();
        full << "  " << code << " = trunc i64 %arg0 to i32\n";
      } else if (paramType == "i32") {
        code = "%arg0";
      } else {
        code = tmp();
        full << "  " << code << " = zext " << paramType << " %arg0 to i32\n";
      }
      full << "  call void @zeno_stage0_proc_exit(i32 " << code
           << ")\n  unreachable\n}\n\n";
      functions_ << full.str();
      return true;
    }
    return false;
  }

  bool emitMemShim(const HirFunction &function, const std::string &sym,
                   const std::string &name) {
    if (name != "core.mem.replace" && name != "mem.replace" &&
        !name.ends_with(".mem.replace"))
      return false;
    if (function.parameters.size() != 2)
      return false;
    if (parameterLlvmType(function, 0) != "ptr")
      return false;
    const std::string valueType = parameterLlvmType(function, 1);
    const std::string resultType =
        llvmType(function.returnType, function.span, true);
    std::ostringstream out;
    out << shimDefinitionPrefix(function) << functionSignature(function, true)
        << " {\nentry:\n";
    if (resultType == "void") {
      out << "  ret void\n}\n\n";
    } else {
      out << "  %old = load " << resultType << ", ptr %arg0\n"
          << "  store " << valueType << " %arg1, ptr %arg0\n"
          << "  ret " << resultType << " %old\n}\n\n";
    }
    functions_ << out.str();
    return true;
  }

  bool emitBuiltinExternalShim(const HirFunction &function) {
    const std::string rawName = function.name;
    const std::string name = normalizedBuiltinName(rawName);
    const std::string sym = functionName(function);
    const std::string retType =
        llvmType(function.returnType, function.span, true);
    if (name.starts_with("__zeno_compare_"))
      return emitCompareHelperShim(function, sym, name);
    if (name.starts_with("__zeno_try_"))
      return emitTryHelperShim(function, sym, name);
    if (name.starts_with("__zeno_ctor_"))
      return emitCtorHelperShim(function, sym, name);
    if (emitSliceShim(function, sym, name))
      return true;
    if (emitMemShim(function, sym, name))
      return true;
    if (emitStringShim(function, sym, name))
      return true;
    if (emitVectorShim(function, sym, name))
      return true;
    if (emitMapShim(function, sym, name))
      return true;
    if (emitWrapperShim(function, sym, name))
      return true;
    if (emitArenaShim(function, sym, name))
      return true;
    if (emitThreadShim(function, sym, name))
      return true;
    if (emitOsShim(function, sym, name))
      return true;
    if ((name == "std.io.println" || name == "std.io.print" ||
         name == "std.io.eprintln" || name == "std.io.eprint") &&
        function.parameters.size() == 1 &&
        llvmType(function.parameters[0].type, function.span) == "{ ptr, i64 }" &&
        retType == "void") {
      const bool isErr = name == "std.io.eprintln" || name == "std.io.eprint";
      const bool newline = name == "std.io.println" || name == "std.io.eprintln";
      const std::string writeFn = isErr ? "@zeno_stage0_io_write_stderr"
                                        : "@zeno_stage0_io_write_stdout";
      ensureDeclaration(writeFn,
                        "declare i32 " + writeFn + "({ ptr, i64 }, ptr)");
      std::string nlConst;
      if (newline)
        nlConst = addStringConstant("\n");
      functions_ << "define private void " << sym << "({ ptr, i64 } %arg0) {\n"
                 << "entry:\n"
                 << "  %written = alloca i64\n"
                 << "  %s0 = call i32 " << writeFn
                 << "({ ptr, i64 } %arg0, ptr %written)\n";
      if (newline) {
        functions_ << "  %nl0 = insertvalue { ptr, i64 } zeroinitializer, ptr "
                   << nlConst << ", 0\n"
                   << "  %nl1 = insertvalue { ptr, i64 } %nl0, i64 1, 1\n"
                   << "  %s1 = call i32 " << writeFn
                   << "({ ptr, i64 } %nl1, ptr %written)\n";
      }
      functions_ << "  ret void\n}\n\n";
      return true;
    }
    if ((name == "Text.len" || name == "Slice.len" || name == "MutSlice.len" ||
         name.ends_with(".len")) &&
        function.parameters.size() == 1 &&
        llvmType(function.parameters[0].type, function.span) == "{ ptr, i64 }" &&
        retType == "i64") {
      functions_ << "define private i64 " << sym << "({ ptr, i64 } %arg0) {\n"
                 << "entry:\n"
                 << "  %len = extractvalue { ptr, i64 } %arg0, 1\n"
                 << "  ret i64 %len\n}\n\n";
      return true;
    }
    if ((name == "Text.startsWith" || name == "Slice.startsWith") &&
        function.parameters.size() == 2 &&
        llvmType(function.parameters[0].type, function.span) == "{ ptr, i64 }" &&
        llvmType(function.parameters[1].type, function.span) == "{ ptr, i64 }" &&
        retType == "i1") {
      ensureDeclaration("@memcmp", "declare i32 @memcmp(ptr, ptr, i64)");
      functions_ << "define private i1 " << sym
                 << "({ ptr, i64 } %arg0, { ptr, i64 } %arg1) {\n"
                 << "entry:\n"
                 << "  %d0 = extractvalue { ptr, i64 } %arg0, 0\n"
                 << "  %l0 = extractvalue { ptr, i64 } %arg0, 1\n"
                 << "  %d1 = extractvalue { ptr, i64 } %arg1, 0\n"
                 << "  %l1 = extractvalue { ptr, i64 } %arg1, 1\n"
                 << "  %fits = icmp uge i64 %l0, %l1\n"
                 << "  br i1 %fits, label %check_zero, label %ret_false\n"
                 << "check_zero:\n"
                 << "  %zero = icmp eq i64 %l1, 0\n"
                 << "  br i1 %zero, label %ret_true, label %do_cmp\n"
                 << "do_cmp:\n"
                 << "  %c = call i32 @memcmp(ptr %d0, ptr %d1, i64 %l1)\n"
                 << "  %eq = icmp eq i32 %c, 0\n"
                 << "  ret i1 %eq\n"
                 << "ret_true:\n  ret i1 true\n"
                 << "ret_false:\n  ret i1 false\n}\n\n";
      return true;
    }
    if ((name == "Text.dropFirst" || name == "Slice.dropFirst") &&
        function.parameters.size() == 2 &&
        llvmType(function.parameters[0].type, function.span) == "{ ptr, i64 }" &&
        llvmType(function.parameters[1].type, function.span) == "i64" &&
        retType == "{ ptr, i64 }") {
      functions_ << "define private { ptr, i64 } " << sym
                 << "({ ptr, i64 } %arg0, i64 %arg1) {\n"
                 << "entry:\n"
                 << "  %d0 = extractvalue { ptr, i64 } %arg0, 0\n"
                 << "  %l0 = extractvalue { ptr, i64 } %arg0, 1\n"
                 << "  %clamp = icmp ugt i64 %arg1, %l0\n"
                 << "  %n = select i1 %clamp, i64 %l0, i64 %arg1\n"
                 << "  %d1 = getelementptr inbounds i8, ptr %d0, i64 %n\n"
                 << "  %l1 = sub i64 %l0, %n\n"
                 << "  %r0 = insertvalue { ptr, i64 } zeroinitializer, ptr %d1, 0\n"
                 << "  %r1 = insertvalue { ptr, i64 } %r0, i64 %l1, 1\n"
                 << "  ret { ptr, i64 } %r1\n}\n\n";
      return true;
    }
    if ((name == "Text.slice" || name == "Slice.slice") &&
        function.parameters.size() == 3 &&
        llvmType(function.parameters[0].type, function.span) == "{ ptr, i64 }" &&
        llvmType(function.parameters[1].type, function.span) == "i64" &&
        llvmType(function.parameters[2].type, function.span) == "i64" &&
        retType == "{ ptr, i64 }") {
      functions_ << "define private { ptr, i64 } " << sym
                 << "({ ptr, i64 } %arg0, i64 %start, i64 %end) {\n"
                 << "entry:\n"
                 << "  %d0 = extractvalue { ptr, i64 } %arg0, 0\n"
                 << "  %d1 = getelementptr inbounds i8, ptr %d0, i64 %start\n"
                 << "  %len = sub i64 %end, %start\n"
                 << "  %r0 = insertvalue { ptr, i64 } zeroinitializer, ptr %d1, 0\n"
                 << "  %r1 = insertvalue { ptr, i64 } %r0, i64 %len, 1\n"
                 << "  ret { ptr, i64 } %r1\n}\n\n";
      return true;
    }
    if (name == "Array.view" && function.parameters.size() == 1 &&
        retType == "{ ptr, i64 }") {
      const auto *paramNode =
          typeNode(resolveAliasType(function.parameters[0].type), function.span);
      const auto *arr = paramNode == nullptr
                            ? nullptr
                            : std::get_if<HirArrayType>(&paramNode->payload);
      if (arr != nullptr) {
        const std::string arrLlvm =
            llvmType(function.parameters[0].type, function.span);
        functions_ << "define private { ptr, i64 } " << sym << "(" << arrLlvm
                   << " %arg0) {\nentry:\n";
        if (arr->length == 0) {
          functions_ << "  ret { ptr, i64 } zeroinitializer\n}\n\n";
        } else {
          ensureDeclaration(
              "@zeno_stage0_allocator_allocate",
              "declare ptr @zeno_stage0_allocator_allocate(i64, i64)");
          functions_ << "  %buf = call ptr @zeno_stage0_allocator_allocate(i64 "
                     << llvmSizeOfExpr(arrLlvm) << ", i64 "
                     << llvmAlignOfExpr(arrLlvm) << ")\n"
                     << "  store " << arrLlvm << " %arg0, ptr %buf\n"
                     << "  %r0 = insertvalue { ptr, i64 } zeroinitializer, ptr "
                        "%buf, 0\n"
                     << "  %r1 = insertvalue { ptr, i64 } %r0, i64 "
                     << arr->length << ", 1\n"
                     << "  ret { ptr, i64 } %r1\n}\n\n";
        }
        return true;
      }
    }
    if (name == "Array.len" && function.parameters.size() == 1 &&
        retType == "i64") {
      const auto *paramNode =
          typeNode(resolveAliasType(function.parameters[0].type), function.span);
      const auto *arr = paramNode == nullptr
                            ? nullptr
                            : std::get_if<HirArrayType>(&paramNode->payload);
      if (arr != nullptr) {
        const std::string arrLlvm =
            llvmType(function.parameters[0].type, function.span);
        functions_ << "define private i64 " << sym << "(" << arrLlvm
                   << " %arg0) {\nentry:\n"
                   << "  ret i64 " << arr->length << "\n}\n\n";
        return true;
      }
    }
    return false;
  }

  void emitExternalDeclarations() {
    for (const auto &function : module_.mir.functions)
      loweredFunctions_.insert(function.hirFunction.value);
    for (const auto &function : module_.hir.functions) {
      currentHirFunction_ = &function;
      validateFunctionInterface(function);
      if (function.isExtern && !loweredFunctions_.contains(function.id.value)) {
        const std::string name = functionName(function);
        if (declaredSymbols_.insert(name).second) {
          if (emitBuiltinExternalShim(function))
            continue;
          declarations_ << "declare " << functionSignature(function, false)
                        << "\n";
        }
      }
    }
    if (!module_.hir.functions.empty())
      declarations_ << '\n';
    currentHirFunction_ = nullptr;
  }

  const MirLocal *local(MirLocalId id, const SourceSpan &span) {
    const auto *value = currentFunction_->find(id);
    if (value == nullptr)
      diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
               "MIR local disappeared after verification");
    return value;
  }

  HirTypeId projectedFieldType(HirTypeId aggregate, std::uint32_t index,
                               const SourceSpan &span) {
    aggregate = resolveAliasType(aggregate);
    const auto *type = typeNode(aggregate, span);
    if (type == nullptr)
      return {};
    return std::visit(
        Overloaded{
            [&](const HirTupleType &tuple) -> HirTypeId {
              if (index < tuple.elements.size())
                return tuple.elements[index];
              diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                       "tuple field projection is out of range");
              return {};
            },
            [&](const HirNamedType &named) -> HirTypeId {
              const auto *declaration = module_.hir.find(named.declaration);
              const auto *structure = declaration == nullptr
                                          ? nullptr
                                          : std::get_if<HirStructDeclaration>(
                                                &declaration->payload);
              if (structure != nullptr) {
                const auto field = std::find_if(
                    structure->fields.begin(), structure->fields.end(),
                    [&](const HirFieldDeclaration &candidate) {
                      return candidate.index == index;
                    });
                if (field != structure->fields.end())
                  return field->type;
              }
              diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                       "named aggregate field projection is unavailable");
              return {};
            },
            [&](const HirArrayType &array) -> HirTypeId {
              if (index < array.length)
                return array.element;
              diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                       "array element projection is out of range");
              return {};
            },
            [&](const auto &) -> HirTypeId {
              diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                       "field projection requires tuple or struct storage");
              return {};
            }},
        type->payload);
  }

  bool projectWrapperValue(PlaceValue &result, const SourceSpan &span) {
    const WrapperKind kind = wrapperKindOf(result.type);
    if (kind == WrapperKind::None)
      return false;
    const auto inner = wrapperInnerType(result.type);
    if (!inner) {
      diagnose(LlvmLoweringDiagnosticCode::UnsupportedType, span,
               "wrapper type has no inner value layout");
      return true;
    }
    const HirTypeId innerType = *inner;
    const std::string innerLlvm = llvmType(innerType, span);
    switch (kind) {
    case WrapperKind::Box: {
      const std::string pointer = temporary();
      *body_ << "  " << pointer << " = load ptr, ptr " << result.pointer
             << "\n";
      result.pointer = pointer;
      break;
    }
    case WrapperKind::Shared: {
      const std::string block = temporary();
      *body_ << "  " << block << " = load ptr, ptr " << result.pointer
             << "\n";
      const std::string pointer = temporary();
      *body_ << "  " << pointer << " = getelementptr inbounds { i64, "
             << innerLlvm << " }, ptr " << block << ", i32 0, i32 1\n";
      result.pointer = pointer;
      break;
    }
    case WrapperKind::MutexGuard: {
      const std::string valueSlot = temporary();
      *body_ << "  " << valueSlot << " = getelementptr inbounds { ptr, ptr }, "
             << "ptr " << result.pointer << ", i32 0, i32 1\n";
      const std::string pointer = temporary();
      *body_ << "  " << pointer << " = load ptr, ptr " << valueSlot << "\n";
      result.pointer = pointer;
      break;
    }
    case WrapperKind::Mutex: {
      const std::string pointer = temporary();
      *body_ << "  " << pointer << " = getelementptr inbounds { ptr, "
             << innerLlvm << " }, ptr " << result.pointer
             << ", i32 0, i32 1\n";
      result.pointer = pointer;
      break;
    }
    case WrapperKind::None:
      break;
    }
    result.type = innerType;
    result.llvmType = innerLlvm;
    result.enumDeclaration.reset();
    result.enumVariantIndex.reset();
    return true;
  }

  bool isSliceLikeType(HirTypeId id, const SourceSpan &span) {
    id = resolveAliasType(id);
    const auto *node = typeNode(id, span);
    if (node == nullptr)
      return false;
    if (std::holds_alternative<HirSliceType>(node->payload))
      return true;
    if (const auto *primitive =
            std::get_if<HirPrimitiveType>(&node->payload))
      return primitive->kind == HirPrimitiveKind::String;
    return isSliceRole(builtinRoleOf(id));
  }

  std::string convertInteger(const std::string &value,
                             const std::string &fromType,
                             const std::string &toType, bool fromSigned) {
    if (fromType == toType)
      return value;
    const std::string result = temporary();
    const auto width = [](const std::string &type) -> unsigned {
      if (type == "i1")
        return 1;
      if (type == "i8")
        return 8;
      if (type == "i16")
        return 16;
      if (type == "i32")
        return 32;
      if (type == "i64")
        return 64;
      if (type == "i128")
        return 128;
      return 0;
    };
    const unsigned from = width(fromType);
    const unsigned to = width(toType);
    if (from == 0 || to == 0) {
      *body_ << "  " << result << " = bitcast " << fromType << ' ' << value
             << " to " << toType << "\n";
    } else if (to < from) {
      *body_ << "  " << result << " = trunc " << fromType << ' ' << value
             << " to " << toType << "\n";
    } else if (to > from) {
      *body_ << "  " << result << " = " << (fromSigned ? "sext" : "zext")
             << ' ' << fromType << ' ' << value << " to " << toType << "\n";
    } else {
      return value;
    }
    return result;
  }

  void loadSliceLength(const std::string &slicePointer,
                       std::string &length) {
    const std::string lengthSlot = temporary();
    *body_ << "  " << lengthSlot << " = getelementptr inbounds { ptr, i64 }, "
           << "ptr " << slicePointer << ", i32 0, i32 1\n";
    length = temporary();
    *body_ << "  " << length << " = load i64, ptr " << lengthSlot << "\n";
  }

  void loadSliceData(const std::string &slicePointer, std::string &data) {
    const std::string dataSlot = temporary();
    *body_ << "  " << dataSlot << " = getelementptr inbounds { ptr, i64 }, "
           << "ptr " << slicePointer << ", i32 0, i32 0\n";
    data = temporary();
    *body_ << "  " << data << " = load ptr, ptr " << dataSlot << "\n";
  }

  std::string localPointerName(MirLocalId id) const {
    if (const auto found = indirectParameterLocals_.find(id.value);
        found != indirectParameterLocals_.end())
      return found->second;
    return "%local." + std::to_string(id.value);
  }

  bool isBorrowAliasLocal(const MirLocal &local, const SourceSpan &span) {
    if (local.kind == MirLocalKind::Parameter ||
        local.kind == MirLocalKind::Return)
      return false;
    if (local.ownership != OwnershipKind::SharedBorrow &&
        local.ownership != OwnershipKind::MutableBorrow)
      return false;
    if (isNever(local.type, span) || isUnit(local.type, span))
      return false;
    if (hirViewKind(module_.hir, local.type) != HirViewKind::None)
      return false;
    return llvmType(local.type, span) != "ptr";
  }

  PlaceValue lowerPlace(const MirPlace &place) {
    const auto *base = local(place.local, place.span);
    if (base == nullptr)
      return {{}, "i8", "null"};
    std::string baseLlvmType = llvmType(base->type, place.span);
    if (borrowReturnLocal_ && place.local == *borrowReturnLocal_)
      baseLlvmType = "ptr";
    std::string basePointer = localPointerName(place.local);
    if (borrowAliasLocals_.contains(place.local.value)) {
      const std::string aliasPointer = temporary();
      *body_ << "  " << aliasPointer << " = load ptr, ptr " << basePointer
             << "\n";
      basePointer = aliasPointer;
    }
    PlaceValue result{base->type, baseLlvmType, basePointer};
    for (const auto &projection : place.projections) {
      std::visit(
          Overloaded{
              [&](const MirDerefProjection &) {
                if (projectWrapperValue(result, place.span))
                  return;
                const auto *node = typeNode(result.type, place.span);
                const auto *reference =
                    node == nullptr
                        ? nullptr
                        : std::get_if<HirReferenceType>(&node->payload);
                if (reference == nullptr) {
                  diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, place.span,
                           "deref projection requires a reference type");
                  return;
                }
                const std::string pointer = temporary();
                *body_ << "  " << pointer << " = load ptr, ptr "
                       << result.pointer << "\n";
                result.type = reference->referent;
                result.llvmType = llvmType(result.type, place.span);
                result.pointer = pointer;
              },
              [&](const MirFieldProjection &field) {
                if (!(result.enumDeclaration && result.enumVariantIndex) &&
                    projectWrapperValue(result, place.span)) {
                  if (!field.type.valid() || result.type == field.type)
                    return;
                  // Auto-projection (`guard.field`) continues with the field
                  // index applied to the projected inner aggregate.
                }
                HirTypeId projected;
                std::string aggregateType = result.llvmType;
                if (result.enumDeclaration && result.enumVariantIndex) {
                  const auto tagged = taggedEnumKind(result.type);
                  if (tagged != TaggedEnumKind::None) {
                    const auto payloads = taggedPayloadTypes(result.type, tagged);
                    std::optional<HirTypeId> payload;
                    if (tagged == TaggedEnumKind::Option) {
                      payload = payloads.first;
                    } else {
                      const auto *declaration =
                          module_.hir.find(*result.enumDeclaration);
                      const auto *enumeration =
                          declaration == nullptr
                              ? nullptr
                              : std::get_if<HirEnumDeclaration>(
                                    &declaration->payload);
                      std::string variantName;
                      if (enumeration != nullptr &&
                          *result.enumVariantIndex <
                              enumeration->variants.size())
                        variantName =
                            enumeration->variants[*result.enumVariantIndex].name;
                      if (variantName == "Err")
                        payload = payloads.second;
                      else if (variantName == "Ok")
                        payload = payloads.first;
                      else
                        payload = *result.enumVariantIndex == 0
                                      ? payloads.first
                                      : payloads.second;
                    }
                    if (!payload || field.index != 0) {
                      diagnose(LlvmLoweringDiagnosticCode::TypeMismatch,
                               place.span,
                               "tagged enum payload field projection is out of "
                               "range");
                    } else {
                      projected = *payload;
                      aggregateType = "{ " + llvmType(*payload, place.span) +
                                      " }";
                    }
                  } else {
                    const auto *declaration =
                        module_.hir.find(*result.enumDeclaration);
                    const auto *enumeration =
                        declaration == nullptr
                            ? nullptr
                            : std::get_if<HirEnumDeclaration>(
                                  &declaration->payload);
                    if (enumeration == nullptr ||
                        *result.enumVariantIndex >=
                            enumeration->variants.size()) {
                      diagnose(LlvmLoweringDiagnosticCode::TypeMismatch,
                               place.span,
                               "downcast variant is unavailable during field "
                               "projection");
                    } else {
                      const auto &variant =
                          enumeration->variants[*result.enumVariantIndex];
                      const auto fields = orderedFields(variant);
                      const auto candidate = std::find_if(
                          fields.begin(), fields.end(), [&](const auto &item) {
                            return item.index == field.index;
                          });
                      if (candidate != fields.end())
                        projected = candidate->type;
                      else
                        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch,
                                 place.span,
                                 "enum payload field projection is out of "
                                 "range");
                      aggregateType = variantPayloadType(variant, place.span);
                    }
                  }
                } else if (isSliceLikeType(result.type, place.span)) {
                  aggregateType = "{ ptr, i64 }";
                } else {
                  projected =
                      projectedFieldType(result.type, field.index, place.span);
                }
                if (projected.valid() && projected != field.type)
                  diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, place.span,
                           "field projection type disagrees with aggregate "
                           "layout");
                const std::string pointer = temporary();
                *body_ << "  " << pointer << " = getelementptr inbounds "
                       << aggregateType << ", ptr " << result.pointer
                       << ", i32 0, i32 " << field.index << "\n";
                result.type = field.type;
                result.llvmType = llvmType(field.type, place.span);
                result.pointer = pointer;
                result.enumDeclaration.reset();
                result.enumVariantIndex.reset();
              },
              [&](const MirIndexProjection &index) {
                const auto *node = typeNode(result.type, place.span);
                const auto *array =
                    node == nullptr ? nullptr
                                    : std::get_if<HirArrayType>(&node->payload);
                const auto *indexLocal = local(index.index, place.span);
                if (indexLocal == nullptr ||
                    !isInteger(indexLocal->type, place.span)) {
                  diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, place.span,
                           "index projection requires an integer index local");
                  return;
                }
                const std::string indexType =
                    llvmType(indexLocal->type, place.span);
                const std::string loadedIndex = temporary();
                *body_ << "  " << loadedIndex << " = load " << indexType
                       << ", ptr " << localPointerName(index.index) << "\n";
                if (array != nullptr) {
                  const std::string pointer = temporary();
                  *body_ << "  " << pointer << " = getelementptr inbounds "
                         << result.llvmType << ", ptr " << result.pointer
                         << ", i32 0, " << indexType << ' ' << loadedIndex
                         << "\n";
                  result.type = array->element;
                  result.llvmType = llvmType(result.type, place.span);
                  result.pointer = pointer;
                  result.enumDeclaration.reset();
                  result.enumVariantIndex.reset();
                  return;
                }
                if (!isSliceLikeType(result.type, place.span)) {
                  diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, place.span,
                           "index projection requires an array or slice");
                  return;
                }
                const HirTypeId element = sliceElementType(result.type);
                if (!element.valid()) {
                  diagnose(LlvmLoweringDiagnosticCode::UnsupportedType,
                           place.span, "slice element type is unavailable");
                  return;
                }
                std::string data;
                loadSliceData(result.pointer, data);
                std::string length;
                loadSliceLength(result.pointer, length);
                const unsigned indexWidth =
                    integerWidth(indexLocal->type, place.span);
                const std::string index64 =
                    indexWidth < 64
                        ? convertInteger(loadedIndex, indexType, "i64",
                                         isSignedInteger(indexLocal->type,
                                                         place.span))
                        : indexWidth > 64
                              ? convertInteger(loadedIndex, indexType, "i64",
                                               false)
                              : loadedIndex;
                const std::string outOfBounds = temporary();
                *body_ << "  " << outOfBounds << " = icmp uge i64 " << index64
                       << ", " << length << "\n";
                emitCheckedBranch(outOfBounds, "index out of bounds",
                                  place.span);
                const std::string pointer = temporary();
                *body_ << "  " << pointer << " = getelementptr inbounds "
                       << llvmType(element, place.span) << ", ptr " << data
                       << ", i64 " << index64 << "\n";
                result.type = element;
                result.llvmType = llvmType(element, place.span);
                result.pointer = pointer;
                result.enumDeclaration.reset();
                result.enumVariantIndex.reset();
              },
              [&](const MirConstantIndexProjection &index) {
                const auto *node = typeNode(result.type, place.span);
                const auto *array =
                    node == nullptr ? nullptr
                                    : std::get_if<HirArrayType>(&node->payload);
                if (array != nullptr) {
                  if (index.minimumLength > array->length ||
                      index.offset >= array->length) {
                    diagnose(LlvmLoweringDiagnosticCode::TypeMismatch,
                             place.span,
                             "constant index projection exceeds array layout");
                    return;
                  }
                  const std::uint64_t offset =
                      index.fromEnd ? array->length - index.offset - 1
                                    : index.offset;
                  const std::string pointer = temporary();
                  *body_ << "  " << pointer << " = getelementptr inbounds "
                         << result.llvmType << ", ptr " << result.pointer
                         << ", i32 0, i64 " << offset << "\n";
                  result.type = array->element;
                  result.llvmType = llvmType(result.type, place.span);
                  result.pointer = pointer;
                  return;
                }
                if (!isSliceLikeType(result.type, place.span)) {
                  diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, place.span,
                           "constant index projection requires an array or "
                           "slice");
                  return;
                }
                const HirTypeId element = sliceElementType(result.type);
                if (!element.valid()) {
                  diagnose(LlvmLoweringDiagnosticCode::UnsupportedType,
                           place.span, "slice element type is unavailable");
                  return;
                }
                std::string data;
                loadSliceData(result.pointer, data);
                std::string length;
                loadSliceLength(result.pointer, length);
                const std::string outOfBounds = temporary();
                *body_ << "  " << outOfBounds << " = icmp uge i64 "
                       << index.offset << ", " << length << "\n";
                emitCheckedBranch(outOfBounds, "index out of bounds",
                                  place.span);
                std::string offset = std::to_string(index.offset);
                if (index.fromEnd) {
                  const std::string adjusted = temporary();
                  *body_ << "  " << adjusted << " = sub i64 " << length
                         << ", " << (index.offset + 1) << "\n";
                  offset = adjusted;
                }
                const std::string pointer = temporary();
                *body_ << "  " << pointer << " = getelementptr inbounds "
                       << llvmType(element, place.span) << ", ptr " << data
                       << ", i64 " << offset << "\n";
                result.type = element;
                result.llvmType = llvmType(element, place.span);
                result.pointer = pointer;
                result.enumDeclaration.reset();
                result.enumVariantIndex.reset();
              },
              [&](const MirDowncastProjection &downcast) {
                const auto tagged = taggedEnumKind(result.type);
                if (tagged != TaggedEnumKind::None) {
                  const auto *type =
                      typeNode(resolveAliasType(result.type), place.span);
                  const auto *named =
                      type == nullptr
                          ? nullptr
                          : std::get_if<HirNamedType>(&type->payload);
                  if (named == nullptr ||
                      named->declaration != downcast.variant) {
                    diagnose(LlvmLoweringDiagnosticCode::TypeMismatch,
                             place.span,
                             "tagged enum downcast disagrees with the named "
                             "layout");
                    return;
                  }
                  std::uint32_t payloadField = 1;
                  if (tagged == TaggedEnumKind::Result) {
                    const auto *declaration =
                        module_.hir.find(named->declaration);
                    const auto *enumeration =
                        declaration == nullptr
                            ? nullptr
                            : std::get_if<HirEnumDeclaration>(
                                  &declaration->payload);
                    std::string variantName;
                    if (enumeration != nullptr &&
                        downcast.variantIndex < enumeration->variants.size())
                      variantName =
                          enumeration->variants[downcast.variantIndex].name;
                    payloadField =
                        variantName == "Err" ||
                                (variantName.empty() &&
                                 downcast.variantIndex != 0)
                            ? 2
                            : 1;
                  }
                  const std::string pointer = temporary();
                  *body_ << "  " << pointer << " = getelementptr inbounds "
                         << result.llvmType << ", ptr " << result.pointer
                         << ", i32 0, i32 " << payloadField << "\n";
                  result.pointer = pointer;
                  result.enumDeclaration = downcast.variant;
                  result.enumVariantIndex = downcast.variantIndex;
                  return;
                }
                const auto *type =
                    typeNode(resolveAliasType(result.type), place.span);
                const auto *named =
                    type == nullptr
                        ? nullptr
                        : std::get_if<HirNamedType>(&type->payload);
                const auto *declaration =
                    named == nullptr
                        ? nullptr
                        : module_.hir.find(named->declaration);
                const auto *enumeration =
                    declaration == nullptr
                        ? nullptr
                        : std::get_if<HirEnumDeclaration>(
                              &declaration->payload);
                if (named == nullptr || enumeration == nullptr ||
                    named->declaration != downcast.variant ||
                    downcast.variantIndex >= enumeration->variants.size()) {
                  diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, place.span,
                           "enum downcast disagrees with the named enum "
                           "layout");
                  return;
                }
                if (enumPayloadWords(*enumeration, place.span) == 0) {
                  diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, place.span,
                           "payload-free enum cannot be downcast to storage");
                  return;
                }
                const std::string pointer = temporary();
                *body_ << "  " << pointer << " = getelementptr inbounds "
                       << result.llvmType << ", ptr " << result.pointer
                       << ", i32 0, i32 1\n";
                result.pointer = pointer;
                result.enumDeclaration = downcast.variant;
                result.enumVariantIndex = downcast.variantIndex;
              }},
          projection);
    }
    return result;
  }

  std::string constant(const HirLiteral &literal) {
    (void)llvmType(literal.type, literal.span);
    const auto *literalPrimitive = primitive(literal.type, literal.span);
    const auto requirePrimitive = [&](HirPrimitiveKind expected,
                                      std::string_view description) {
      if (literalPrimitive == nullptr || literalPrimitive->kind != expected)
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, literal.span,
                 std::string(description) +
                     " constant disagrees with its HIR type");
    };
    return std::visit(
        Overloaded{
            [&](const HirUnitValue &) -> std::string {
              if (literalPrimitive != nullptr &&
                  literalPrimitive->kind != HirPrimitiveKind::Unit)
                diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, literal.span,
                         "Unit constant disagrees with its HIR type");
              // `None` and `?` failure paths are materialized as zeroed
              // Option/Result aggregates while their template payload is Unit.
              return "zeroinitializer";
            },
            [&](const HirNullValue &) -> std::string {
              if (!isPointer(literal.type, literal.span))
                diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, literal.span,
                         "null literal requires reference or function type");
              return "null";
            },
            [&](bool value) -> std::string {
              requirePrimitive(HirPrimitiveKind::Bool, "Bool");
              return value ? "1" : "0";
            },
            [&](std::int64_t value) -> std::string {
              if (literalPrimitive == nullptr ||
                  !isSignedInteger(literal.type, literal.span))
                diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, literal.span,
                         "signed integer constant disagrees with its HIR type");
              return std::to_string(value);
            },
            [&](std::uint64_t value) -> std::string {
              if (literalPrimitive == nullptr ||
                  !isInteger(literal.type, literal.span) ||
                  isSignedInteger(literal.type, literal.span) ||
                  literalPrimitive->kind == HirPrimitiveKind::Bool)
                diagnose(
                    LlvmLoweringDiagnosticCode::TypeMismatch, literal.span,
                    "unsigned integer constant disagrees with its HIR type");
              return std::to_string(value);
            },
            [&](double value) -> std::string {
              if (!isFloat(literal.type, literal.span)) {
                diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, literal.span,
                         "floating constant has a non-floating HIR type");
              }
              std::ostringstream out;
              out << std::scientific
                  << std::setprecision(
                         std::numeric_limits<double>::max_digits10)
                  << value;
              return out.str();
            },
            [&](char32_t value) -> std::string {
              requirePrimitive(HirPrimitiveKind::Char, "Char");
              return std::to_string(static_cast<std::uint32_t>(value));
            },
            [&](const std::string &value) -> std::string {
              const bool stringLike =
                  (literalPrimitive != nullptr &&
                   literalPrimitive->kind == HirPrimitiveKind::String) ||
                  isSliceLikeType(literal.type, literal.span);
              if (!stringLike)
                diagnose(LlvmLoweringDiagnosticCode::TypeMismatch,
                         literal.span,
                         "String constant disagrees with its HIR type");
              const std::string global = addStringConstant(value);
              return "{ ptr " + global + ", i64 " +
                     std::to_string(value.size()) + " }";
            }},
        literal.value);
  }

  bool typesCompatible(HirTypeId left, HirTypeId right,
                       const SourceSpan &span) {
    if (left == right)
      return true;
    if (!left.valid() || !right.valid())
      return false;
    const auto *leftNode = module_.hir.find(left);
    const auto *rightNode = module_.hir.find(right);
    if (leftNode == nullptr || rightNode == nullptr)
      return false;
    const auto stringLike = [&](const HirType *node) {
      if (const auto *primitive =
              std::get_if<HirPrimitiveType>(&node->payload))
        return primitive->kind == HirPrimitiveKind::String;
      return isSliceLikeType(node->id, span);
    };
    if (stringLike(leftNode) && stringLike(rightNode))
      return true;
    return std::holds_alternative<HirSliceType>(leftNode->payload) &&
           std::holds_alternative<HirSliceType>(rightNode->payload);
  }

  void poisonTransferredOperand(const MirOperand &operand) {
    const auto *copy = std::get_if<MirCopyOperand>(&operand);
    if (copy == nullptr)
      return;
    const MirPlace &sourcePlace = copy->place;
    if (placeHasDeref(sourcePlace))
      return;
    const auto *sourceLocal = currentFunction_->find(sourcePlace.local);
    const bool sourceIsOwnedLocal =
        sourceLocal != nullptr &&
        sourceLocal->ownership == OwnershipKind::Owned &&
        sourceLocal->kind != MirLocalKind::Parameter &&
        !indirectParameterLocals_.contains(sourcePlace.local.value) &&
        !borrowAliasLocals_.contains(sourcePlace.local.value);
    if (!sourceIsOwnedLocal)
      return;
    const PlaceValue source = lowerPlace(sourcePlace);
    if (isMoveOnlyStorageType(source.type)) {
      *body_ << "  store " << source.llvmType << " zeroinitializer, ptr "
             << source.pointer << "\n";
    }
  }

  Value lowerOperand(const MirOperand &operand, const SourceSpan &span) {
    return std::visit(
        Overloaded{
            [&](const MirCopyOperand &value) {
              const auto place = lowerPlace(value.place);
              const std::string loaded = temporary();
              *body_ << "  " << loaded << " = load " << place.llvmType
                     << ", ptr " << place.pointer << "\n";
              return Value{place.type, place.llvmType, loaded};
            },
            [&](const MirMoveOperand &value) {
              const auto place = lowerPlace(value.place);
              const std::string loaded = temporary();
              *body_ << "  " << loaded << " = load " << place.llvmType
                     << ", ptr " << place.pointer << "\n";
              // Owned runtime buffers have no copy constructor in MIR yet;
              // poison the moved-from storage only when this function owns the
              // local slot so cleanup cannot double free it without corrupting
              // borrowed/caller storage.
              const auto *sourceLocal =
                  currentFunction_->find(value.place.local);
              const bool sourceIsOwnedLocal =
                  sourceLocal != nullptr &&
                  sourceLocal->ownership == OwnershipKind::Owned &&
                  sourceLocal->kind != MirLocalKind::Parameter &&
                  !indirectParameterLocals_.contains(value.place.local.value) &&
                  !borrowAliasLocals_.contains(value.place.local.value);
              if (isMoveOnlyStorageType(place.type) &&
                  !placeHasDeref(value.place) && sourceIsOwnedLocal)
                *body_ << "  store " << place.llvmType
                       << " zeroinitializer, ptr " << place.pointer << "\n";
              return Value{place.type, place.llvmType, loaded};
            },
            [&](const MirConstantOperand &value) {
              return Value{value.literal.type,
                           llvmType(value.literal.type, value.literal.span),
                           constant(value.literal)};
            },
            [&](const MirFunctionOperand &value) {
              const auto *function = module_.hir.find(value.function);
              if (function == nullptr) {
                diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                         "function operand target is unavailable");
                return Value{{}, "ptr", "null"};
              }
              if (!value.genericArguments.empty())
                diagnose(LlvmLoweringDiagnosticCode::InvalidFunctionInterface,
                         span,
                         "generic function operand reached LLVM before "
                         "monomorphization");
              return Value{{}, "ptr", functionName(*function)};
            }},
        operand);
  }

  Value lowerUnary(const MirUnaryRvalue &unary, const SourceSpan &span) {
    Value operand = lowerOperand(unary.operand, span);
    const std::string result = temporary();
    switch (unary.operation) {
    case HirUnaryOperator::Negate:
      if (isFloat(operand.type, span)) {
        *body_ << "  " << result << " = fneg " << operand.llvmType << ' '
               << operand.expression << "\n";
      } else if (isInteger(operand.type, span)) {
        const unsigned width = integerWidth(operand.type, span);
        if (isSignedInteger(operand.type, span) && width > 1 &&
            width <= 128) {
          const std::string suffix = std::to_string(width);
          const std::string intrinsic = "@llvm.ssub.with.overflow.i" + suffix;
          ensureDeclaration(
              intrinsic,
              "declare { i" + suffix + ", i1 } " + intrinsic + "(i" + suffix +
                  ", i" + suffix + ")");
          const std::string pair = temporary();
          const std::string overflow = temporary();
          *body_ << "  " << pair << " = call { i" << suffix << ", i1 } "
                 << intrinsic << "(i" << suffix << " 0, " << operand.llvmType
                 << ' ' << operand.expression << ")\n";
          *body_ << "  " << result << " = extractvalue { i" << suffix
                 << ", i1 } " << pair << ", 0\n";
          *body_ << "  " << overflow << " = extractvalue { i" << suffix
                 << ", i1 } " << pair << ", 1\n";
          emitCheckedBranch(overflow, "integer negation overflow", span);
        } else {
          *body_ << "  " << result << " = sub " << operand.llvmType << " 0, "
                 << operand.expression << "\n";
        }
      } else {
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                 "negation requires an integer or floating operand");
      }
      break;
    case HirUnaryOperator::LogicalNot:
      if (operand.llvmType != "i1")
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                 "logical not requires Bool");
      *body_ << "  " << result << " = xor i1 " << operand.expression
             << ", true\n";
      break;
    case HirUnaryOperator::BitwiseNot:
      if (!isInteger(operand.type, span))
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                 "bitwise not requires an integer");
      *body_ << "  " << result << " = xor " << operand.llvmType << ' '
             << operand.expression << ", -1\n";
      break;
    case HirUnaryOperator::Dereference: {
      const auto *node = typeNode(operand.type, span);
      const auto *reference =
          node == nullptr ? nullptr
                          : std::get_if<HirReferenceType>(&node->payload);
      if (reference == nullptr) {
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                 "unary dereference requires a reference");
        break;
      }
      const std::string loadedType = llvmType(reference->referent, span);
      *body_ << "  " << result << " = load " << loadedType << ", ptr "
             << operand.expression << "\n";
      return {reference->referent, loadedType, result};
    }
    }
    return {operand.type, operand.llvmType, result};
  }

  std::string emitSliceEquals(const std::string &lhs, const std::string &rhs) {
    ensureDeclaration("@memcmp", "declare i32 @memcmp(ptr, ptr, i64)");
    const std::string d0 = temporary();
    const std::string l0 = temporary();
    const std::string d1 = temporary();
    const std::string l1 = temporary();
    const std::string lenEq = temporary();
    const std::string resSlot = temporary();
    const std::string checkZeroLbl =
        "zeno.eq.zero." + std::to_string(failureCounter_++);
    const std::string cmpLbl =
        "zeno.eq.cmp." + std::to_string(failureCounter_++);
    const std::string setTrueLbl =
        "zeno.eq.true." + std::to_string(failureCounter_++);
    const std::string doneLbl =
        "zeno.eq.done." + std::to_string(failureCounter_++);
    *body_ << "  " << resSlot << " = alloca i1\n"
           << "  store i1 false, ptr " << resSlot << "\n"
           << "  " << d0 << " = extractvalue { ptr, i64 } " << lhs << ", 0\n"
           << "  " << l0 << " = extractvalue { ptr, i64 } " << lhs << ", 1\n"
           << "  " << d1 << " = extractvalue { ptr, i64 } " << rhs << ", 0\n"
           << "  " << l1 << " = extractvalue { ptr, i64 } " << rhs << ", 1\n"
           << "  " << lenEq << " = icmp eq i64 " << l0 << ", " << l1 << "\n"
           << "  br i1 " << lenEq << ", label %" << checkZeroLbl
           << ", label %" << doneLbl << "\n"
           << checkZeroLbl << ":\n";
    const std::string isZero = temporary();
    *body_ << "  " << isZero << " = icmp eq i64 " << l0 << ", 0\n"
           << "  br i1 " << isZero << ", label %" << setTrueLbl << ", label %"
           << cmpLbl << "\n"
           << setTrueLbl << ":\n"
           << "  store i1 true, ptr " << resSlot << "\n"
           << "  br label %" << doneLbl << "\n"
           << cmpLbl << ":\n";
    const std::string cmpVal = temporary();
    const std::string cmpEq = temporary();
    *body_ << "  " << cmpVal << " = call i32 @memcmp(ptr " << d0 << ", ptr "
           << d1 << ", i64 " << l0 << ")\n"
           << "  " << cmpEq << " = icmp eq i32 " << cmpVal << ", 0\n"
           << "  store i1 " << cmpEq << ", ptr " << resSlot << "\n"
           << "  br label %" << doneLbl << "\n"
           << doneLbl << ":\n";
    const std::string eqLoaded = temporary();
    *body_ << "  " << eqLoaded << " = load i1, ptr " << resSlot << "\n";
    return eqLoaded;
  }

  std::optional<std::string> emitValueEquals(const Value &left,
                                             const Value &right,
                                             const SourceSpan &span) {
    if (left.llvmType != right.llvmType)
      return std::nullopt;
    if (isUnit(left.type, span))
      return std::string("true");
    if (isFloat(left.type, span)) {
      const std::string out = temporary();
      *body_ << "  " << out << " = fcmp oeq " << left.llvmType << ' '
             << left.expression << ", " << right.expression << "\n";
      return out;
    }
    if (isInteger(left.type, span) || isPointer(left.type, span)) {
      const std::string out = temporary();
      *body_ << "  " << out << " = icmp eq " << left.llvmType << ' '
             << left.expression << ", " << right.expression << "\n";
      return out;
    }
    if (left.llvmType == "{ ptr, i64 }")
      return emitSliceEquals(left.expression, right.expression);

    const HirTypeId resolvedType = resolveAliasType(left.type);
    const auto *node = typeNode(resolvedType, span);
    if (node == nullptr)
      return std::nullopt;

    if (const auto *tuple = std::get_if<HirTupleType>(&node->payload)) {
      std::string acc = "true";
      for (std::size_t i = 0; i < tuple->elements.size(); ++i) {
        const std::string elemLlvm = llvmType(tuple->elements[i], span);
        const std::string eL = temporary();
        const std::string eR = temporary();
        *body_ << "  " << eL << " = extractvalue " << left.llvmType << ' '
               << left.expression << ", " << i << "\n"
               << "  " << eR << " = extractvalue " << right.llvmType << ' '
               << right.expression << ", " << i << "\n";
        const auto elemEq = emitValueEquals(
            {tuple->elements[i], elemLlvm, eL},
            {tuple->elements[i], elemLlvm, eR}, span);
        if (!elemEq)
          return std::nullopt;
        if (acc == "true") {
          acc = *elemEq;
        } else {
          const std::string combined = temporary();
          *body_ << "  " << combined << " = and i1 " << acc << ", " << *elemEq
                 << "\n";
          acc = combined;
        }
      }
      return acc;
    }

    if (const auto *array = std::get_if<HirArrayType>(&node->payload)) {
      if (array->length == 0)
        return std::string("true");
      ensureDeclaration("@memcmp", "declare i32 @memcmp(ptr, ptr, i64)");
      const std::string aL = temporary();
      const std::string aR = temporary();
      const std::string cmp = temporary();
      const std::string eq = temporary();
      *body_ << "  " << aL << " = alloca " << left.llvmType << "\n"
             << "  store " << left.llvmType << ' ' << left.expression
             << ", ptr " << aL << "\n"
             << "  " << aR << " = alloca " << right.llvmType << "\n"
             << "  store " << right.llvmType << ' ' << right.expression
             << ", ptr " << aR << "\n"
             << "  " << cmp << " = call i32 @memcmp(ptr " << aL << ", ptr "
             << aR << ", i64 " << llvmSizeOfExpr(left.llvmType) << ")\n"
             << "  " << eq << " = icmp eq i32 " << cmp << ", 0\n";
      return eq;
    }

    const auto tagged = taggedEnumKind(resolvedType);
    if (tagged != TaggedEnumKind::None) {
      const auto payloads = taggedPayloadTypes(resolvedType, tagged);
      const std::string resSlot = temporary();
      const std::string tL = temporary();
      const std::string tR = temporary();
      const std::string tagEq = temporary();
      const std::string sameTagLbl =
          "zeno.teq.same." + std::to_string(failureCounter_++);
      const std::string trueArmLbl =
          "zeno.teq.t." + std::to_string(failureCounter_++);
      const std::string falseArmLbl =
          "zeno.teq.f." + std::to_string(failureCounter_++);
      const std::string doneLbl =
          "zeno.teq.done." + std::to_string(failureCounter_++);
      *body_ << "  " << resSlot << " = alloca i1\n"
             << "  store i1 false, ptr " << resSlot << "\n"
             << "  " << tL << " = extractvalue " << left.llvmType << ' '
             << left.expression << ", 0\n"
             << "  " << tR << " = extractvalue " << right.llvmType << ' '
             << right.expression << ", 0\n"
             << "  " << tagEq << " = icmp eq i1 " << tL << ", " << tR << "\n"
             << "  br i1 " << tagEq << ", label %" << sameTagLbl << ", label %"
             << doneLbl << "\n"
             << sameTagLbl << ":\n"
             << "  br i1 " << tL << ", label %" << trueArmLbl << ", label %"
             << falseArmLbl << "\n"
             << trueArmLbl << ":\n";
      if (payloads.first) {
        const std::string pLlvm = llvmType(*payloads.first, span);
        const std::string pL = temporary();
        const std::string pR = temporary();
        *body_ << "  " << pL << " = extractvalue " << left.llvmType << ' '
               << left.expression << ", 1\n"
               << "  " << pR << " = extractvalue " << right.llvmType << ' '
               << right.expression << ", 1\n";
        const auto eqFirst = emitValueEquals({*payloads.first, pLlvm, pL},
                                             {*payloads.first, pLlvm, pR}, span);
        if (!eqFirst)
          return std::nullopt;
        *body_ << "  store i1 " << *eqFirst << ", ptr " << resSlot << "\n";
      } else {
        *body_ << "  store i1 true, ptr " << resSlot << "\n";
      }
      *body_ << "  br label %" << doneLbl << "\n" << falseArmLbl << ":\n";
      if (tagged == TaggedEnumKind::Result && payloads.second) {
        const std::string eLlvm = llvmType(*payloads.second, span);
        const std::string eL = temporary();
        const std::string eR = temporary();
        const std::size_t errIdx = payloads.first ? 2 : 1;
        *body_ << "  " << eL << " = extractvalue " << left.llvmType << ' '
               << left.expression << ", " << errIdx << "\n"
               << "  " << eR << " = extractvalue " << right.llvmType << ' '
               << right.expression << ", " << errIdx << "\n";
        const auto eqSecond = emitValueEquals(
            {*payloads.second, eLlvm, eL}, {*payloads.second, eLlvm, eR}, span);
        if (!eqSecond)
          return std::nullopt;
        *body_ << "  store i1 " << *eqSecond << ", ptr " << resSlot << "\n";
      } else {
        *body_ << "  store i1 true, ptr " << resSlot << "\n";
      }
      *body_ << "  br label %" << doneLbl << "\n" << doneLbl << ":\n";
      const std::string out = temporary();
      *body_ << "  " << out << " = load i1, ptr " << resSlot << "\n";
      return out;
    }

    if (const auto *named = std::get_if<HirNamedType>(&node->payload)) {
      const auto *decl = module_.hir.find(named->declaration);
      if (decl != nullptr &&
          std::holds_alternative<HirEnumDeclaration>(decl->payload)) {
        const auto &enumeration = std::get<HirEnumDeclaration>(decl->payload);
        const auto payloadWords = enumPayloadWords(enumeration, span);
        if (payloadWords == 0) {
          const std::string tL = temporary();
          const std::string tR = temporary();
          const std::string eq = temporary();
          *body_ << "  " << tL << " = extractvalue " << left.llvmType << ' '
                 << left.expression << ", 0\n"
                 << "  " << tR << " = extractvalue " << right.llvmType << ' '
                 << right.expression << ", 0\n"
                 << "  " << eq << " = icmp eq i32 " << tL << ", " << tR << "\n";
          return eq;
        }
        ensureDeclaration("@memcmp", "declare i32 @memcmp(ptr, ptr, i64)");
        const std::string aL = temporary();
        const std::string aR = temporary();
        const std::string cmp = temporary();
        const std::string eq = temporary();
        *body_ << "  " << aL << " = alloca " << left.llvmType << "\n"
               << "  store " << left.llvmType << ' ' << left.expression
               << ", ptr " << aL << "\n"
               << "  " << aR << " = alloca " << right.llvmType << "\n"
               << "  store " << right.llvmType << ' ' << right.expression
               << ", ptr " << aR << "\n"
               << "  " << cmp << " = call i32 @memcmp(ptr " << aL << ", ptr "
               << aR << ", i64 " << llvmSizeOfExpr(left.llvmType) << ")\n"
               << "  " << eq << " = icmp eq i32 " << cmp << ", 0\n";
        return eq;
      }
    }
    return std::nullopt;
  }

  Value lowerBinary(const MirBinaryRvalue &binary, const SourceSpan &span) {
    Value left = lowerOperand(binary.left, span);
    Value right = lowerOperand(binary.right, span);
    if (left.type != right.type || left.llvmType != right.llvmType)
      diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
               "binary operands have different semantic types");
    if ((binary.operation == HirBinaryOperator::Equal ||
         binary.operation == HirBinaryOperator::NotEqual) &&
        !isFloat(left.type, span) && !isInteger(left.type, span) &&
        !isPointer(left.type, span)) {
      if (const auto eq = emitValueEquals(left, right, span)) {
        std::string finalExpr = *eq;
        if (binary.operation == HirBinaryOperator::NotEqual) {
          finalExpr = temporary();
          *body_ << "  " << finalExpr << " = xor i1 " << *eq << ", true\n";
        }
        return {boolType(span), "i1", finalExpr};
      }
    }
    const bool floating = isFloat(left.type, span);
    const bool integer = isInteger(left.type, span);
    const bool signedInteger = isSignedInteger(left.type, span);
    const unsigned width = integer ? integerWidth(left.type, span) : 0;
    const std::string result = temporary();
    std::string opcode;
    bool comparison = false;
    bool checked = false;
    const std::string suffix = std::to_string(width);
    const std::string llvmResultTuple =
        "{ i" + suffix + ", i1 }";
    const auto emitOverflowIntrinsic = [&](std::string_view kind) {
      if (width <= 1 || width > 128)
        return false;
      const std::string intrinsic = "@llvm." +
                                    std::string(kind) + ".with.overflow.i" +
                                    suffix;
      ensureDeclaration(intrinsic,
                        "declare " + llvmResultTuple + " " + intrinsic +
                            "(i" + suffix + ", i" + suffix + ")");
      const std::string pair = temporary();
      const std::string overflow = temporary();
      *body_ << "  " << pair << " = call " << llvmResultTuple << ' '
             << intrinsic << "(i" << suffix << ' ' << left.expression
             << ", i" << suffix << ' ' << right.expression << ")\n";
      *body_ << "  " << result << " = extractvalue " << llvmResultTuple << ' '
             << pair << ", 0\n";
      *body_ << "  " << overflow << " = extractvalue " << llvmResultTuple
             << ' ' << pair << ", 1\n";
      emitCheckedBranch(overflow, "integer arithmetic overflow", span);
      return true;
    };
    const auto signedMinimumLiteral = [&]() -> std::string {
      switch (width) {
      case 8:
        return "-128";
      case 16:
        return "-32768";
      case 32:
        return "-2147483648";
      case 64:
        return "-9223372036854775808";
      case 128:
        return "-170141183460469231731687303715884105728";
      default:
        return "0";
      }
    };

    switch (binary.operation) {
    case HirBinaryOperator::Add:
      if (floating) {
        opcode = "fadd";
      } else {
        checked = integer;
        if (!emitOverflowIntrinsic(signedInteger ? "sadd" : "uadd"))
          opcode = "add";
      }
      break;
    case HirBinaryOperator::Subtract:
      if (floating) {
        opcode = "fsub";
      } else {
        checked = integer;
        if (!emitOverflowIntrinsic(signedInteger ? "ssub" : "usub"))
          opcode = "sub";
      }
      break;
    case HirBinaryOperator::Multiply:
      if (floating) {
        opcode = "fmul";
      } else {
        checked = integer;
        if (!emitOverflowIntrinsic(signedInteger ? "smul" : "umul"))
          opcode = "mul";
      }
      break;
    case HirBinaryOperator::AddWrapping:
      opcode = floating ? "fadd" : "add";
      break;
    case HirBinaryOperator::SubtractWrapping:
      opcode = floating ? "fsub" : "sub";
      break;
    case HirBinaryOperator::MultiplyWrapping:
      opcode = floating ? "fmul" : "mul";
      break;
    case HirBinaryOperator::Divide:
      opcode = floating ? "fdiv" : signedInteger ? "sdiv" : "udiv";
      checked = !floating && integer && width > 1;
      break;
    case HirBinaryOperator::Remainder:
      opcode = floating ? "frem" : signedInteger ? "srem" : "urem";
      checked = !floating && integer && width > 1;
      break;
    case HirBinaryOperator::LogicalAnd:
    case HirBinaryOperator::BitAnd:
      opcode = "and";
      break;
    case HirBinaryOperator::LogicalOr:
    case HirBinaryOperator::BitOr:
      opcode = "or";
      break;
    case HirBinaryOperator::BitXor:
      opcode = "xor";
      break;
    case HirBinaryOperator::ShiftLeft:
      opcode = "shl";
      checked = !floating && integer && width > 1;
      break;
    case HirBinaryOperator::ShiftRight:
      opcode = signedInteger ? "ashr" : "lshr";
      checked = !floating && integer && width > 1;
      break;
    case HirBinaryOperator::Equal:
      opcode = floating ? "fcmp oeq" : "icmp eq";
      comparison = true;
      break;
    case HirBinaryOperator::NotEqual:
      opcode = floating ? "fcmp une" : "icmp ne";
      comparison = true;
      break;
    case HirBinaryOperator::Less:
      opcode = floating ? "fcmp olt" : signedInteger ? "icmp slt" : "icmp ult";
      comparison = true;
      break;
    case HirBinaryOperator::LessEqual:
      opcode = floating ? "fcmp ole" : signedInteger ? "icmp sle" : "icmp ule";
      comparison = true;
      break;
    case HirBinaryOperator::Greater:
      opcode = floating ? "fcmp ogt" : signedInteger ? "icmp sgt" : "icmp ugt";
      comparison = true;
      break;
    case HirBinaryOperator::GreaterEqual:
      opcode = floating ? "fcmp oge" : signedInteger ? "icmp sge" : "icmp uge";
      comparison = true;
      break;
    }
    if (!floating && !integer && !isPointer(left.type, span))
      diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
               "binary operation requires scalar operands");
    if (isPointer(left.type, span) &&
        binary.operation != HirBinaryOperator::Equal &&
        binary.operation != HirBinaryOperator::NotEqual)
      diagnose(LlvmLoweringDiagnosticCode::UnsupportedOperation, span,
               "only equality comparisons are defined for references");
    if ((binary.operation == HirBinaryOperator::LogicalAnd ||
         binary.operation == HirBinaryOperator::LogicalOr) &&
        left.llvmType != "i1")
      diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
               "logical binary operation requires Bool operands");

    if (checked && integer && width > 1) {
      if (binary.operation == HirBinaryOperator::Divide ||
          binary.operation == HirBinaryOperator::Remainder) {
        const std::string isZero = temporary();
        *body_ << "  " << isZero << " = icmp eq " << left.llvmType << ' '
               << right.expression << ", 0\n";
        emitCheckedBranch(isZero, "division by zero", span);
        if (signedInteger) {
          const std::string minusOne = temporary();
          *body_ << "  " << minusOne << " = icmp eq " << left.llvmType << ' '
                 << right.expression << ", -1\n";
          const std::string isMin = temporary();
          *body_ << "  " << isMin << " = icmp eq " << left.llvmType << ' '
                 << left.expression << ", " << signedMinimumLiteral() << "\n";
          const std::string overflowDiv = temporary();
          *body_ << "  " << overflowDiv << " = and i1 " << minusOne << ", "
                 << isMin << "\n";
          emitCheckedBranch(overflowDiv, "signed division overflow", span);
        }
      } else if (binary.operation == HirBinaryOperator::ShiftLeft ||
                 binary.operation == HirBinaryOperator::ShiftRight) {
        const std::string badShift = temporary();
        *body_ << "  " << badShift << " = icmp uge " << left.llvmType << ' '
               << right.expression << ", " << width << "\n";
        emitCheckedBranch(badShift, "shift amount out of range", span);
      }
    }
    if (!opcode.empty()) {
      *body_ << "  " << result << " = " << opcode << ' ' << left.llvmType
             << ' ' << left.expression << ", " << right.expression << "\n";
    }
    return {comparison ? boolType(span) : left.type,
            comparison ? "i1" : left.llvmType, result};
  }

  HirTypeId boolType(const SourceSpan &span) {
    const auto found =
        std::find_if(module_.hir.types.begin(), module_.hir.types.end(),
                     [](const HirType &type) {
                       const auto *primitive =
                           std::get_if<HirPrimitiveType>(&type.payload);
                       return primitive != nullptr &&
                              primitive->kind == HirPrimitiveKind::Bool;
                     });
    if (found == module_.hir.types.end()) {
      diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
               "comparison result requires a Bool HIR type");
      return {};
    }
    return found->id;
  }

  Value lowerCast(const MirCastRvalue &cast, const SourceSpan &span) {
    Value value = lowerOperand(cast.operand, span);
    const std::string targetType = llvmType(cast.target, span);
    if (value.type == cast.target || value.llvmType == targetType)
      return {cast.target, targetType, value.expression};
    const std::string result = temporary();
    std::string opcode;
    if (isInteger(value.type, span) && isInteger(cast.target, span)) {
      const unsigned sourceWidth = integerWidth(value.type, span);
      const unsigned targetWidth = integerWidth(cast.target, span);
      if (targetWidth == 1 && sourceWidth != 1) {
        *body_ << "  " << result << " = icmp ne " << value.llvmType << ' '
               << value.expression << ", 0\n";
        return {cast.target, targetType, result};
      }
      if (targetWidth < sourceWidth)
        opcode = "trunc";
      else if (targetWidth > sourceWidth)
        opcode = isSignedInteger(value.type, span) ? "sext" : "zext";
      else
        return {cast.target, targetType, value.expression};
    } else if (isInteger(value.type, span) && isFloat(cast.target, span)) {
      opcode = isSignedInteger(value.type, span) ? "sitofp" : "uitofp";
    } else if (isFloat(value.type, span) && isInteger(cast.target, span)) {
      if (integerWidth(cast.target, span) == 1) {
        *body_ << "  " << result << " = fcmp une " << value.llvmType << ' '
               << value.expression << ", 0.0\n";
        return {cast.target, targetType, result};
      }
      opcode = isSignedInteger(cast.target, span) ? "fptosi" : "fptoui";
    } else if (isFloat(value.type, span) && isFloat(cast.target, span)) {
      opcode = value.llvmType == "double" ? "fptrunc" : "fpext";
    } else if (isPointer(value.type, span) && isInteger(cast.target, span)) {
      opcode = "ptrtoint";
    } else if (isInteger(value.type, span) && isPointer(cast.target, span)) {
      opcode = "inttoptr";
    } else if (isPointer(value.type, span) && isPointer(cast.target, span)) {
      return {cast.target, targetType, value.expression};
    } else {
      diagnose(LlvmLoweringDiagnosticCode::UnsupportedOperation, span,
               "cast has no stage0 scalar LLVM lowering");
      return {cast.target, targetType, value.expression};
    }
    *body_ << "  " << result << " = " << opcode << ' ' << value.llvmType << ' '
           << value.expression << " to " << targetType << "\n";
    return {cast.target, targetType, result};
  }

  Value lowerAggregate(const MirAggregateRvalue &aggregate, HirTypeId target,
                       const SourceSpan &span) {
    if (aggregate.kind == MirAggregateKind::EnumVariant) {
      const auto *targetNode = typeNode(resolveAliasType(target), span);
      const auto *named =
          targetNode == nullptr
              ? nullptr
              : std::get_if<HirNamedType>(&targetNode->payload);
      const auto *declaration =
          named == nullptr ? nullptr : module_.hir.find(named->declaration);
      const auto tagged = taggedEnumKind(target);
      if (tagged != TaggedEnumKind::None) {
        if (named == nullptr || !aggregate.enumVariant) {
          diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                   "tagged enum aggregate lacks its destination identity");
          return {target, llvmType(target, span), "zeroinitializer"};
        }
        if (aggregate.declaration &&
            *aggregate.declaration != named->declaration) {
          diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                   "tagged enum aggregate identity disagrees with destination");
        }
        const auto *enumeration =
            declaration == nullptr
                ? nullptr
                : std::get_if<HirEnumDeclaration>(&declaration->payload);
        const std::uint32_t variantIndex =
            aggregate.enumVariant->variantIndex;
        std::string variantName;
        if (enumeration != nullptr && variantIndex < enumeration->variants.size())
          variantName = enumeration->variants[variantIndex].name;
        const auto payloads = taggedPayloadTypes(target, tagged);
        std::optional<HirTypeId> payload;
        std::uint32_t payloadField = 1;
        bool present = false;
        if (tagged == TaggedEnumKind::Option) {
          if (!variantName.empty())
            present = variantName == "Some";
          else
            present = !aggregate.fields.empty();
          payload = payloads.first;
        } else {
          if (!variantName.empty())
            present = variantName == "Ok";
          else
            present = !aggregate.fields.empty();
          if (present) {
            payload = payloads.first;
            payloadField = 1;
          } else {
            payload = payloads.second;
            payloadField = 2;
          }
        }
        if (present && !payload) {
          diagnose(LlvmLoweringDiagnosticCode::UnsupportedType, span,
                   "tagged enum payload type is unavailable");
        }
        if (!aggregate.fields.empty() && aggregate.fields.size() != 1) {
          diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                   "tagged enum variant expects at most one payload operand");
        }
        const std::string aggregateType = llvmType(target, span);
        const std::string storage = temporary();
        *body_ << "  " << storage << " = alloca " << aggregateType << "\n";
        *body_ << "  store " << aggregateType << " zeroinitializer, ptr "
               << storage << "\n";
        const std::string tagPointer = temporary();
        *body_ << "  " << tagPointer << " = getelementptr inbounds "
               << aggregateType << ", ptr " << storage << ", i32 0, i32 0\n";
        *body_ << "  store i1 " << (present ? "1" : "0") << ", ptr "
               << tagPointer << "\n";
        if (!aggregate.fields.empty() && payload) {
          Value field = lowerOperand(aggregate.fields.front(), span);
          poisonTransferredOperand(aggregate.fields.front());
          if (!typesCompatible(field.type, *payload, span))
            diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                     "tagged enum payload type disagrees with variant layout");
          const std::string payloadPointer = temporary();
          *body_ << "  " << payloadPointer << " = getelementptr inbounds "
                 << aggregateType << ", ptr " << storage << ", i32 0, i32 "
                 << payloadField << "\n";
          *body_ << "  store " << field.llvmType << ' ' << field.expression
                 << ", ptr " << payloadPointer << "\n";
        }
        const std::string loaded = temporary();
        *body_ << "  " << loaded << " = load " << aggregateType << ", ptr "
               << storage << "\n";
        return {target, aggregateType, loaded};
      }
      const auto *enumeration =
          declaration == nullptr
              ? nullptr
              : std::get_if<HirEnumDeclaration>(&declaration->payload);
      if (named == nullptr || enumeration == nullptr ||
          !aggregate.declaration ||
          *aggregate.declaration != named->declaration ||
          !aggregate.enumVariant ||
          aggregate.enumVariant->variantIndex >=
              enumeration->variants.size()) {
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                 "enum aggregate identity disagrees with destination layout");
        return {target, llvmType(target, span), "zeroinitializer"};
      }
      if (!aggregate.genericArguments.empty() ||
          !named->arguments.empty() ||
          !enumeration->genericParameters.empty()) {
        diagnose(LlvmLoweringDiagnosticCode::InvalidFunctionInterface, span,
                 "generic enum reached LLVM before monomorphization");
        return {target, llvmType(target, span), "zeroinitializer"};
      }
      const auto &variant =
          enumeration->variants[aggregate.enumVariant->variantIndex];
      if (aggregate.enumVariant->discriminant != variant.discriminant) {
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                 "MIR enum discriminant disagrees with HIR variant layout");
      }
      const auto fields = orderedFields(variant);
      if (fields.size() != aggregate.fields.size()) {
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                 "enum payload operand count disagrees with variant layout");
      }

      const std::string aggregateType = llvmType(target, span);
      const std::string storage = temporary();
      *body_ << "  " << storage << " = alloca " << aggregateType << "\n";
      *body_ << "  store " << aggregateType << " zeroinitializer, ptr "
             << storage << "\n";
      const std::string tagPointer = temporary();
      *body_ << "  " << tagPointer << " = getelementptr inbounds "
             << aggregateType << ", ptr " << storage << ", i32 0, i32 0\n";
      *body_ << "  store i32 " << variant.discriminant << ", ptr "
             << tagPointer << "\n";

      if (!aggregate.fields.empty()) {
        if (enumPayloadWords(*enumeration, span) == 0) {
          diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                   "enum payload has no allocated storage");
        } else {
          const std::string payloadPointer = temporary();
          *body_ << "  " << payloadPointer << " = getelementptr inbounds "
                 << aggregateType << ", ptr " << storage
                 << ", i32 0, i32 1\n";
          const std::string payloadType = variantPayloadType(variant, span);
          for (std::size_t index = 0;
               index < std::min(fields.size(), aggregate.fields.size());
               ++index) {
            Value field = lowerOperand(aggregate.fields[index], span);
            poisonTransferredOperand(aggregate.fields[index]);
            if (field.type != fields[index].type)
              diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                       "enum payload field type disagrees with variant layout");
            const std::string fieldPointer = temporary();
            *body_ << "  " << fieldPointer << " = getelementptr inbounds "
                   << payloadType << ", ptr " << payloadPointer
                   << ", i32 0, i32 " << index << "\n";
            *body_ << "  store " << field.llvmType << ' ' << field.expression
                   << ", ptr " << fieldPointer << "\n";
          }
        }
      }
      const std::string loaded = temporary();
      *body_ << "  " << loaded << " = load " << aggregateType << ", ptr "
             << storage << "\n";
      return {target, aggregateType, loaded};
    }
    if (aggregate.kind == MirAggregateKind::Closure) {
      diagnose(LlvmLoweringDiagnosticCode::UnsupportedOperation, span,
               "closure aggregate requires a finalized runtime layout");
    }
    if (aggregate.enumVariant)
      diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
               "non-enum aggregate carries a variant identity");
    if (!aggregate.genericArguments.empty())
      diagnose(LlvmLoweringDiagnosticCode::InvalidFunctionInterface, span,
               "generic aggregate reached LLVM before monomorphization");
    const WrapperKind wrapper = wrapperKindOf(target);
    if (wrapper != WrapperKind::None) {
      const auto inner = wrapperInnerType(target);
      if (!inner) {
        diagnose(LlvmLoweringDiagnosticCode::UnsupportedType, span,
                 "wrapper aggregate has no inner value type");
        return {target, llvmType(target, span), "zeroinitializer"};
      }
      const std::string innerLlvm = llvmType(*inner, span);
      const std::string aggregateType = llvmType(target, span);
      if (aggregate.fields.empty()) {
        return {target, aggregateType, "zeroinitializer"};
      }
      if (aggregate.fields.size() != 1)
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                 "wrapper aggregate expects one inner value operand");
      Value value = lowerOperand(aggregate.fields.front(), span);
      poisonTransferredOperand(aggregate.fields.front());
      if (!typesCompatible(value.type, *inner, span))
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                 "wrapper aggregate payload disagrees with inner type");
      const std::string valueStorage = temporary();
      *body_ << "  " << valueStorage << " = alloca " << innerLlvm << "\n";
      *body_ << "  store " << value.llvmType << ' ' << value.expression
             << ", ptr " << valueStorage << "\n";
      if (wrapper == WrapperKind::Box) {
        ensureDeclaration(
            "@zeno_stage0_box_init_copy_default",
            "declare i32 @zeno_stage0_box_init_copy_default(ptr, ptr, i64, i64)");
        const std::string boxStorage = temporary();
        *body_ << "  " << boxStorage << " = alloca " << aggregateType << "\n";
        *body_ << "  store " << aggregateType << " zeroinitializer, ptr "
               << boxStorage << "\n";
        const std::string status = temporary();
        *body_ << "  " << status
               << " = call i32 @zeno_stage0_box_init_copy_default(ptr "
               << boxStorage << ", ptr " << valueStorage << ", i64 "
               << llvmSizeOfExpr(innerLlvm) << ", i64 "
               << llvmAlignOfExpr(innerLlvm) << ")\n";
        const std::string loaded = temporary();
        *body_ << "  " << loaded << " = load " << aggregateType << ", ptr "
               << boxStorage << "\n";
        return {target, aggregateType, loaded};
      }
      if (wrapper == WrapperKind::Shared) {
        ensureDeclaration(
            "@zeno_stage0_allocator_allocate",
            "declare ptr @zeno_stage0_allocator_allocate(i64, i64)");
        const std::string blockLlvm = "{ i64, " + innerLlvm + " }";
        const std::string block = temporary();
        *body_ << "  " << block
               << " = call ptr @zeno_stage0_allocator_allocate(i64 "
               << llvmSizeOfExpr(blockLlvm) << ", i64 "
               << llvmAlignOfExpr(blockLlvm) << ")\n";
        *body_ << "  store i64 1, ptr " << block << "\n";
        const std::string valuePointer = temporary();
        *body_ << "  " << valuePointer << " = getelementptr inbounds { i64, "
               << innerLlvm << " }, ptr " << block << ", i32 0, i32 1\n";
        *body_ << "  store " << value.llvmType << ' ' << value.expression
               << ", ptr " << valuePointer << "\n";
        const std::string first = temporary();
        *body_ << "  " << first << " = insertvalue { ptr } zeroinitializer, "
               << "ptr " << block << ", 0\n";
        return {target, aggregateType, first};
      }
      if (wrapper == WrapperKind::MutexGuard) {
        const std::string first = temporary();
        *body_ << "  " << first
               << " = insertvalue { ptr, ptr } zeroinitializer, ptr null, 0\n";
        const std::string second = temporary();
        *body_ << "  " << second << " = insertvalue { ptr, ptr } " << first
               << ", ptr " << valueStorage << ", 1\n";
        return {target, aggregateType, second};
      }
      const std::string mutexStorage = temporary();
      *body_ << "  " << mutexStorage << " = alloca " << aggregateType << "\n";
      *body_ << "  store " << aggregateType << " zeroinitializer, ptr "
             << mutexStorage << "\n";
      const std::string valuePointer = temporary();
      *body_ << "  " << valuePointer << " = getelementptr inbounds "
             << aggregateType << ", ptr " << mutexStorage
             << ", i32 0, i32 1\n";
      *body_ << "  store " << value.llvmType << ' ' << value.expression
             << ", ptr " << valuePointer << "\n";
      const std::string loaded = temporary();
      *body_ << "  " << loaded << " = load " << aggregateType << ", ptr "
             << mutexStorage << "\n";
      return {target, aggregateType, loaded};
    }
    if (isSliceLikeType(target, span)) {
      if (aggregate.fields.empty())
        return {target, "{ ptr, i64 }", "zeroinitializer"};
      if (aggregate.fields.size() == 1) {
        Value value = lowerOperand(aggregate.fields.front(), span);
        if (value.llvmType == "{ ptr, i64 }")
          return {target, "{ ptr, i64 }", value.expression};
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                 "slice aggregate requires a slice or data/length operands");
        return {target, "{ ptr, i64 }", "zeroinitializer"};
      }
      if (aggregate.fields.size() != 2) {
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                 "slice aggregate expects data and length operands");
        return {target, "{ ptr, i64 }", "zeroinitializer"};
      }
      Value data = lowerOperand(aggregate.fields[0], span);
      Value length = lowerOperand(aggregate.fields[1], span);
      std::string dataValue = data.expression;
      if (data.llvmType != "ptr")
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                 "slice data operand must be a pointer");
      const std::string lengthValue =
          length.llvmType == "i64"
              ? length.expression
              : convertInteger(length.expression, length.llvmType, "i64",
                               isSignedInteger(length.type, span));
      const std::string first = temporary();
      *body_ << "  " << first << " = insertvalue { ptr, i64 } "
             << "zeroinitializer, ptr " << dataValue << ", 0\n";
      const std::string second = temporary();
      *body_ << "  " << second << " = insertvalue { ptr, i64 } " << first
             << ", i64 " << lengthValue << ", 1\n";
      return {target, "{ ptr, i64 }", second};
    }
    const auto *targetNode = typeNode(resolveAliasType(target), span);
    if (targetNode != nullptr) {
      const bool kindMatches = std::visit(
          Overloaded{[&](const HirTupleType &) {
                       return aggregate.kind == MirAggregateKind::Tuple;
                     },
                     [&](const HirArrayType &) {
                       return aggregate.kind == MirAggregateKind::Array;
                     },
                     [&](const HirNamedType &named) {
                       return aggregate.kind == MirAggregateKind::Struct &&
                              (!aggregate.declaration ||
                               *aggregate.declaration == named.declaration);
                     },
                     [&](const auto &) { return false; }},
          targetNode->payload);
      if (!kindMatches)
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                 "aggregate kind or declaration disagrees with destination "
                 "layout");
    }
    const auto expectedFields = aggregateFieldTypes(target, span);
    if (expectedFields && expectedFields->size() != aggregate.fields.size())
      diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
               "aggregate operand count disagrees with destination layout");
    const std::string aggregateType = llvmType(target, span);
    std::string expression = "zeroinitializer";
    for (std::size_t index = 0; index < aggregate.fields.size(); ++index) {
      Value field = lowerOperand(aggregate.fields[index], span);
      poisonTransferredOperand(aggregate.fields[index]);
      const HirTypeId expected =
          expectedFields && index < expectedFields->size()
              ? (*expectedFields)[index]
              : projectedFieldType(target, static_cast<std::uint32_t>(index),
                                   span);
      if (expected.valid() && expected != field.type)
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                 "aggregate field type disagrees with destination layout");
      const std::string inserted = temporary();
      *body_ << "  " << inserted << " = insertvalue " << aggregateType << ' '
             << expression << ", " << field.llvmType << ' ' << field.expression
             << ", " << index << "\n";
      expression = inserted;
    }
    return {target, aggregateType, expression};
  }

  std::optional<std::vector<HirTypeId>>
  aggregateFieldTypes(HirTypeId target, const SourceSpan &span) {
    target = resolveAliasType(target);
    const auto *node = typeNode(target, span);
    if (node == nullptr)
      return std::nullopt;
    return std::visit(
        Overloaded{[](const HirTupleType &tuple)
                       -> std::optional<std::vector<HirTypeId>> {
                     return tuple.elements;
                   },
                   [](const HirArrayType &array)
                       -> std::optional<std::vector<HirTypeId>> {
                     return std::vector<HirTypeId>(array.length, array.element);
                   },
                   [&](const HirNamedType &named)
                       -> std::optional<std::vector<HirTypeId>> {
                     const auto *declaration =
                         module_.hir.find(named.declaration);
                     const auto *structure =
                         declaration == nullptr
                             ? nullptr
                             : std::get_if<HirStructDeclaration>(
                                   &declaration->payload);
                     if (structure == nullptr)
                       return std::nullopt;
                     auto fields = structure->fields;
                     std::sort(fields.begin(), fields.end(),
                               [](const auto &left, const auto &right) {
                                 return left.index < right.index;
                               });
                     std::vector<HirTypeId> result;
                     result.reserve(fields.size());
                     for (const auto &field : fields)
                       result.push_back(field.type);
                     return result;
                   },
                   [](const auto &) -> std::optional<std::vector<HirTypeId>> {
                     return std::nullopt;
                   }},
        node->payload);
  }

  Value lowerRvalue(const MirRvalue &rvalue, HirTypeId destination,
                    const SourceSpan &span) {
    return std::visit(
        Overloaded{
            [&](const MirUseRvalue &value) {
              return lowerOperand(value.operand, span);
            },
            [&](const MirUnaryRvalue &value) {
              return lowerUnary(value, span);
            },
            [&](const MirBinaryRvalue &value) {
              return lowerBinary(value, span);
            },
            [&](const MirBorrowRvalue &value) {
              const auto place = lowerPlace(value.place);
              return Value{destination, "ptr", place.pointer};
            },
            [&](const MirAggregateRvalue &value) {
              return lowerAggregate(value, destination, span);
            },
            [&](const MirCastRvalue &value) { return lowerCast(value, span); },
            [&](const MirLenRvalue &value) {
              const auto place = lowerPlace(value.place);
              const std::string destinationType = llvmType(destination, span);
              const auto *node = typeNode(place.type, span);
              const auto *array =
                  node == nullptr ? nullptr
                                  : std::get_if<HirArrayType>(&node->payload);
              if (array != nullptr) {
                const std::string constantLength =
                    std::to_string(array->length);
                const std::string converted =
                    convertInteger(constantLength, "i64", destinationType,
                                   false);
                return Value{destination, destinationType, converted};
              }
              if (isSliceLikeType(place.type, span)) {
                std::string length;
                loadSliceLength(place.pointer, length);
                const std::string converted =
                    convertInteger(length, "i64", destinationType, false);
                return Value{destination, destinationType, converted};
              }
              diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                       "len rvalue requires an array, slice, or Text place");
              return Value{destination, destinationType, "0"};
            },
            [&](const MirDiscriminantRvalue &value) {
              const auto place = lowerPlace(value.place);
              const std::string destinationType = llvmType(destination, span);
              if (place.enumDeclaration) {
                diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                         "discriminant rvalue requires a whole enum place");
                return Value{destination, destinationType, "0"};
              }
              const auto tagged = taggedEnumKind(place.type);
              if (tagged != TaggedEnumKind::None) {
                const std::string pointer = temporary();
                *body_ << "  " << pointer << " = getelementptr inbounds "
                       << place.llvmType << ", ptr " << place.pointer
                       << ", i32 0, i32 0\n";
                const std::string loaded = temporary();
                *body_ << "  " << loaded << " = load i1, ptr " << pointer
                       << "\n";
                const std::string converted =
                    convertInteger(loaded, "i1", destinationType, false);
                return Value{destination, destinationType, converted};
              }
              if (enumDeclaration(place.type, span) == nullptr) {
                diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                         "discriminant rvalue requires a whole enum place");
                return Value{destination, destinationType, "0"};
              }
              if (integerWidth(destination, span) != 32) {
                diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                         "enum discriminant destination must be a 32-bit "
                         "integer");
              }
              const std::string pointer = temporary();
              *body_ << "  " << pointer << " = getelementptr inbounds "
                     << place.llvmType << ", ptr " << place.pointer
                     << ", i32 0, i32 0\n";
              const std::string loaded = temporary();
              *body_ << "  " << loaded << " = load i32, ptr " << pointer
                     << "\n";
              return Value{destination, destinationType,
                           convertInteger(loaded, "i32", destinationType,
                                          false)};
            }},
        rvalue);
  }

  void lowerStatement(const MirStatement &statement) {
    const auto pendingAlias = pendingAliasBindingLocal_;
    pendingAliasBindingLocal_.reset();
    std::visit(
        Overloaded{[&](const MirAssignStatement &assign) {
                     const auto *destinationLocal =
                         currentFunction_->find(assign.destination.local);
                     if (borrowReturnLocal_ &&
                         assign.destination.local == *borrowReturnLocal_ &&
                         assign.destination.projections.empty()) {
                       if (const auto *borrow =
                               std::get_if<MirBorrowRvalue>(&assign.value)) {
                         const auto src = lowerPlace(borrow->place);
                         *body_ << "  store ptr " << src.pointer
                                << ", ptr %local."
                                << assign.destination.local.value << "\n";
                         return;
                       }
                       if (const auto *use =
                               std::get_if<MirUseRvalue>(&assign.value)) {
                         const MirPlace *sourcePlace = nullptr;
                         if (const auto *copy =
                                 std::get_if<MirCopyOperand>(&use->operand))
                           sourcePlace = &copy->place;
                         else if (const auto *move =
                                      std::get_if<MirMoveOperand>(&use->operand))
                           sourcePlace = &move->place;
                         if (sourcePlace != nullptr) {
                           const auto src = lowerPlace(*sourcePlace);
                           *body_ << "  store ptr " << src.pointer
                                  << ", ptr %local."
                                  << assign.destination.local.value << "\n";
                           return;
                         }
                       }
                     }
                     const bool nonPtrBorrowDestination =
                         destinationLocal != nullptr &&
                         borrowAliasLocals_.contains(
                             assign.destination.local.value) &&
                         assign.destination.projections.empty();
                     if (destinationLocal != nullptr &&
                         assign.destination.projections.empty() &&
                         std::holds_alternative<MirBorrowRvalue>(
                             assign.value) &&
                         (nonPtrBorrowDestination ||
                          (hirViewKind(module_.hir, destinationLocal->type) !=
                               HirViewKind::None &&
                           llvmType(destinationLocal->type, statement.span) !=
                               "ptr"))) {
                       // Borrow-return / view loan provenance marker; the
                       // actual value or alias pointer is stored separately.
                       return;
                     }
                     if (nonPtrBorrowDestination) {
                       if (const auto *use =
                               std::get_if<MirUseRvalue>(&assign.value)) {
                         const MirPlace *sourcePlace = nullptr;
                         bool isMoveOperand = false;
                         if (const auto *copy =
                                 std::get_if<MirCopyOperand>(&use->operand)) {
                           sourcePlace = &copy->place;
                         } else if (const auto *move =
                                        std::get_if<MirMoveOperand>(
                                            &use->operand)) {
                           sourcePlace = &move->place;
                           isMoveOperand = true;
                         }
                         const bool shouldBindAlias =
                             sourcePlace != nullptr &&
                             (destinationLocal->ownership ==
                                  OwnershipKind::SharedBorrow ||
                              pendingAlias == assign.destination.local.value ||
                              (!isMoveOperand &&
                               borrowAliasLocals_.contains(
                                   sourcePlace->local.value)));
                         if (shouldBindAlias) {
                           const auto src = lowerPlace(*sourcePlace);
                           *body_ << "  store ptr " << src.pointer
                                  << ", ptr %local."
                                  << assign.destination.local.value << "\n";
                           return;
                         }
                       }
                     }
                     const auto destination = lowerPlace(assign.destination);
                     Value value = lowerRvalue(assign.value, destination.type,
                                               statement.span);
                     if (!typesCompatible(value.type, destination.type,
                                          statement.span) ||
                         value.llvmType != destination.llvmType)
                       diagnose(
                           LlvmLoweringDiagnosticCode::TypeMismatch,
                           statement.span,
                           "assignment rvalue type disagrees with destination");
                     *body_ << "  store " << destination.llvmType << ' '
                            << value.expression << ", ptr "
                            << destination.pointer << "\n";
                     // A container value copied from an owned local/temp slot
                     // to another storage slot transfers the single runtime
                     // buffer owner; never poison borrowed/parameter slots.
                     if (isMoveOnlyStorageType(destination.type)) {
                       const MirOperand *sourceOperand = nullptr;
                       if (const auto *use =
                               std::get_if<MirUseRvalue>(&assign.value))
                         sourceOperand = &use->operand;
                       const MirPlace *sourcePlace = nullptr;
                       if (sourceOperand != nullptr) {
                         if (const auto *copy =
                                 std::get_if<MirCopyOperand>(sourceOperand))
                           sourcePlace = &copy->place;
                         else if (const auto *move =
                                      std::get_if<MirMoveOperand>(
                                          sourceOperand))
                           sourcePlace = &move->place;
                       }
                       const auto *sourceLocal =
                           sourcePlace == nullptr
                               ? nullptr
                               : currentFunction_->find(sourcePlace->local);
                       const bool sourceIsOwnedLocal =
                           sourceLocal != nullptr &&
                           sourceLocal->ownership == OwnershipKind::Owned &&
                           sourceLocal->kind != MirLocalKind::Parameter &&
                           !indirectParameterLocals_.contains(
                               sourcePlace->local.value) &&
                           !borrowAliasLocals_.contains(
                               sourcePlace->local.value);
                       if (sourcePlace != nullptr && sourceIsOwnedLocal &&
                           !placeHasDeref(*sourcePlace) &&
                           !(sourcePlace->local == assign.destination.local &&
                             sourcePlace->projections ==
                                 assign.destination.projections)) {
                         const PlaceValue source = lowerPlace(*sourcePlace);
                         if (source.llvmType == destination.llvmType)
                           *body_ << "  store " << source.llvmType
                                  << " zeroinitializer, ptr " << source.pointer
                                  << "\n";
                       }
                     }
                   },
                   [&](const MirStorageLiveStatement &live) {
                     if (borrowAliasLocals_.contains(live.local.value))
                       pendingAliasBindingLocal_ = live.local.value;
                   },
                   [](const MirStorageDeadStatement &) {},
                   [&](const MirSetDropFlagStatement &flag) {
                     *body_ << "  store i1 " << (flag.value ? "true" : "false")
                            << ", ptr %dropflag." << flag.flag.value << "\n";
                   },
                   [&](const MirDeinitStatement &deinit) {
                     // Deinitialization changes MIR ownership state, but emits
                     // no machine operation until drop glue exists.
                     (void)lowerPlace(deinit.place);
                   },
                   [&](const MirSuspendStatement &) {
                     diagnose(LlvmLoweringDiagnosticCode::UnsupportedOperation,
                              statement.span,
                              "async suspension state machines are lowered "
                              "after bootstrap (E9001)");
                   }},
        statement.payload);
  }

  struct Callee {
    std::string name;
    const HirFunctionType *indirectType = nullptr;
    const HirFunction *directFunction = nullptr;
  };

  Callee lowerCallee(const MirOperand &operand, const SourceSpan &span) {
    if (const auto *direct = std::get_if<MirFunctionOperand>(&operand)) {
      const auto *function = module_.hir.find(direct->function);
      if (function == nullptr) {
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                 "call target function is unavailable");
        return {"null", nullptr, nullptr};
      }
      if (!direct->genericArguments.empty())
        diagnose(LlvmLoweringDiagnosticCode::InvalidFunctionInterface, span,
                 "generic call reached LLVM before monomorphization");
      if (!function->isExtern &&
          !loweredFunctions_.contains(function->id.value))
        diagnose(LlvmLoweringDiagnosticCode::InvalidFunctionInterface, span,
                 "direct call target has neither a MIR body nor an extern "
                 "declaration");
      return {functionName(*function), nullptr, function};
    }
    Value value = lowerOperand(operand, span);
    const auto *node = typeNode(value.type, span);
    const auto *functionType =
        node == nullptr ? nullptr
                        : std::get_if<HirFunctionType>(&node->payload);
    if (functionType == nullptr)
      diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
               "indirect call operand does not have function type");
    return {value.expression, functionType, nullptr};
  }

  static const MirPlace *placeOfOperand(const MirOperand &operand) {
    return std::visit(
        Overloaded{
            [](const MirCopyOperand &value) -> const MirPlace * {
              return &value.place;
            },
            [](const MirMoveOperand &value) -> const MirPlace * {
              return &value.place;
            },
            [](const auto &) -> const MirPlace * { return nullptr; }},
        operand);
  }

  std::string vtableForConcrete(const std::string &interfaceName,
                                HirTypeId concreteType,
                                const SourceSpan &span) {
    const std::string concrete = concreteTypeName(concreteType);
    const auto found = vtableSymbols_.find({interfaceName, concrete});
    if (found != vtableSymbols_.end())
      return found->second;
    diagnose(LlvmLoweringDiagnosticCode::UnsupportedType, span,
             "dyn interface " + interfaceName +
                 " has no vtable for concrete type " + concrete);
    return "null";
  }

  Value lowerDynArgument(const HirFunction &callee, std::size_t index,
                         const MirOperand &operand, const SourceSpan &span) {
    const HirTypeId paramType = callee.parameters[index].type;
    const std::string interfaceName = dynInterfaceNameOf(paramType);
    const bool pointerAbi = parameterUsesPointerAbi(callee, index);
    const std::string expectedLlvm = parameterLlvmType(callee, index);
    const auto makeSpilledFat = [&](const std::string &dataPtr,
                                    const std::string &vtablePtr) -> Value {
      const std::string fat = temporary();
      *body_ << "  " << fat
             << " = insertvalue { ptr, ptr } zeroinitializer, ptr " << dataPtr
             << ", 0\n";
      const std::string fat2 = temporary();
      *body_ << "  " << fat2 << " = insertvalue { ptr, ptr } " << fat
             << ", ptr " << vtablePtr << ", 1\n";
      if (!pointerAbi)
        return Value{paramType, expectedLlvm, fat2};
      const std::string slot = temporary();
      *body_ << "  " << slot << " = alloca { ptr, ptr }\n  store { ptr, ptr } "
             << fat2 << ", ptr " << slot << "\n";
      return Value{paramType, "ptr", slot};
    };
    const MirPlace *operandPlace = placeOfOperand(operand);
    if (operandPlace != nullptr) {
      const PlaceValue place = lowerPlace(*operandPlace);
      if (isDynInterfaceType(place.type)) {
        if (pointerAbi)
          return Value{paramType, "ptr", place.pointer};
        const std::string loaded = temporary();
        *body_ << "  " << loaded << " = load { ptr, ptr }, ptr " << place.pointer
               << "\n";
        return Value{paramType, "{ ptr, ptr }", loaded};
      }
      if (const auto *node = module_.hir.find(place.type);
          node != nullptr &&
          std::holds_alternative<HirReferenceType>(node->payload)) {
        Value value = lowerOperand(operand, span);
        if (isDynInterfaceType(value.type)) {
          if (pointerAbi)
            return Value{paramType, "ptr", value.expression};
          const std::string loaded = temporary();
          *body_ << "  " << loaded << " = load { ptr, ptr }, ptr "
                 << value.expression << "\n";
          return Value{paramType, "{ ptr, ptr }", loaded};
        }
      }
      const std::string vtable =
          vtableForConcrete(interfaceName, place.type, span);
      return makeSpilledFat(place.pointer, vtable);
    }
    Value value = lowerOperand(operand, span);
    if (isDynInterfaceType(value.type)) {
      if (!pointerAbi)
        return Value{paramType, expectedLlvm, value.expression};
      const std::string slot = temporary();
      *body_ << "  " << slot << " = alloca { ptr, ptr }\n  store { ptr, ptr } "
             << value.expression << ", ptr " << slot << "\n";
      return Value{paramType, "ptr", slot};
    }
    const std::string spill = temporary();
    *body_ << "  " << spill << " = alloca " << value.llvmType << "\n  store "
           << value.llvmType << ' ' << value.expression << ", ptr " << spill
           << "\n";
    const std::string vtable =
        vtableForConcrete(interfaceName, value.type, span);
    return makeSpilledFat(spill, vtable);
  }

  bool lowerInterfaceDispatch(const MirCallTerminator &call, const Callee &callee,
                              const SourceSpan &span) {
    const HirFunction &interfaceMethod = *callee.directFunction;
    const std::string interfaceName = interfaceShortName(interfaceMethod.name);
    const std::string methodName = interfaceMethodName(interfaceMethod.name);
    const auto group = interfaceMethodGroups_.find(interfaceName);
    if (group == interfaceMethodGroups_.end() || group->second.empty()) {
      diagnose(LlvmLoweringDiagnosticCode::UnsupportedOperation, span,
               "interface method has no interface declaration group");
      return false;
    }
    std::size_t slot = group->second.size();
    for (std::size_t index = 0; index < group->second.size(); ++index) {
      if (interfaceMethodName(group->second[index]->name) == methodName) {
        slot = index;
        break;
      }
    }
    if (slot == group->second.size()) {
      diagnose(LlvmLoweringDiagnosticCode::UnsupportedOperation, span,
               "interface method is absent from its vtable group");
      return false;
    }
    if (call.arguments.empty()) {
      diagnose(LlvmLoweringDiagnosticCode::InvalidFunctionInterface, span,
               "dyn dispatch requires a receiver argument");
      return false;
    }
    std::string dataPtr;
    std::string vtablePtr;
    const MirOperand &receiverOperand = call.arguments[0];
    if (const MirPlace *receiverPlace = placeOfOperand(receiverOperand)) {
      const PlaceValue place = lowerPlace(*receiverPlace);
      if (isDynInterfaceType(place.type)) {
        dataPtr = temporary();
        *body_ << "  " << dataPtr << " = load ptr, ptr " << place.pointer
               << "\n";
        const std::string vtableSlot = temporary();
        *body_ << "  " << vtableSlot
               << " = getelementptr inbounds { ptr, ptr }, ptr " << place.pointer
               << ", i32 0, i32 1\n";
        vtablePtr = temporary();
        *body_ << "  " << vtablePtr << " = load ptr, ptr " << vtableSlot
               << "\n";
      } else {
        dataPtr = place.pointer;
        vtablePtr = vtableForConcrete(interfaceName, place.type, span);
      }
    } else {
      Value value = lowerOperand(receiverOperand, span);
      if (isDynInterfaceType(value.type)) {
        const std::string slotPtr = temporary();
        *body_ << "  " << slotPtr << " = alloca { ptr, ptr }\n  store { ptr, "
                  "ptr } "
               << value.expression << ", ptr " << slotPtr << "\n";
        dataPtr = temporary();
        *body_ << "  " << dataPtr << " = load ptr, ptr " << slotPtr << "\n";
        const std::string vtableSlot = temporary();
        *body_ << "  " << vtableSlot
               << " = getelementptr inbounds { ptr, ptr }, ptr " << slotPtr
               << ", i32 0, i32 1\n";
        vtablePtr = temporary();
        *body_ << "  " << vtablePtr << " = load ptr, ptr " << vtableSlot
               << "\n";
      } else {
        const std::string slotPtr = temporary();
        *body_ << "  " << slotPtr << " = alloca " << value.llvmType << "\n"
               << "  store " << value.llvmType << ' ' << value.expression
               << ", ptr " << slotPtr << "\n";
        dataPtr = slotPtr;
        vtablePtr = vtableForConcrete(interfaceName, value.type, span);
      }
    }
    std::vector<Value> rest;
    for (std::size_t index = 1; index < call.arguments.size(); ++index) {
      if (index < interfaceMethod.parameters.size() &&
          parameterUsesPointerAbi(interfaceMethod, index))
        rest.push_back(lowerPointerArgument(
            call.arguments[index], interfaceMethod.parameters[index].type,
            span));
      else
        rest.push_back(lowerOperand(call.arguments[index], span));
    }
    const std::string functionSlot = temporary();
    *body_ << "  " << functionSlot << " = getelementptr inbounds ptr, ptr "
           << vtablePtr << ", i64 " << slot << "\n";
    const std::string function = temporary();
    *body_ << "  " << function << " = load ptr, ptr " << functionSlot << "\n";
    const bool borrowReturn =
        interfaceMethod.returnMode != HirReturnMode::Owned;
    const std::string resultType =
        borrowReturn ? std::string("ptr")
                     : llvmType(interfaceMethod.returnType, span, true);
    const bool returnsVoid = resultType == "void";
    std::string result;
    if (!returnsVoid)
      result = temporary();
    *body_ << "  ";
    if (!returnsVoid)
      *body_ << result << " = ";
    *body_ << "call " << resultType << ' ' << function << "(ptr " << dataPtr;
    for (const auto &argument : rest)
      *body_ << ", " << argument.llvmType << ' ' << argument.expression;
    *body_ << ")\n";
    if (call.destination) {
      const auto *destinationLocal =
          currentFunction_->find(call.destination->local);
      const bool aliasDestination =
          borrowReturn && !returnsVoid && destinationLocal != nullptr &&
          borrowAliasLocals_.contains(destinationLocal->id.value) &&
          call.destination->projections.empty();
      if (aliasDestination) {
        *body_ << "  store ptr " << result << ", ptr %local."
               << destinationLocal->id.value << "\n";
      } else {
        const auto destination = lowerPlace(*call.destination);
        if (returnsVoid) {
          if (!isUnit(destination.type, span))
            diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                     "void call has a non-Unit destination");
          *body_ << "  store {} zeroinitializer, ptr " << destination.pointer
                 << "\n";
        } else {
          if (!typesCompatible(destination.type, interfaceMethod.returnType,
                               span))
            diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                     "call destination type disagrees with return type");
          if (borrowReturn && destination.llvmType != "ptr") {
            const std::string value = temporary();
            *body_ << "  " << value << " = load " << destination.llvmType
                   << ", ptr " << result << "\n";
            *body_ << "  store " << destination.llvmType << ' ' << value
                   << ", ptr " << destination.pointer << "\n";
          } else {
            *body_ << "  store " << resultType << ' ' << result << ", ptr "
                   << destination.pointer << "\n";
          }
        }
      }
    } else if (!returnsVoid) {
      diagnose(LlvmLoweringDiagnosticCode::InvalidFunctionInterface, span,
               "non-void call result has no MIR destination");
    }
    *body_ << "  br label %" << blockName(call.next.target) << "\n";
    return true;
  }

  Value lowerPointerArgument(const MirOperand &operand, HirTypeId parameterType,
                             const SourceSpan &span) {
    const auto *placeOperand = std::visit(
        Overloaded{
            [](const MirCopyOperand &value) -> const MirPlace * {
              return &value.place;
            },
            [](const MirMoveOperand &value) -> const MirPlace * {
              return &value.place;
            },
            [](const auto &) -> const MirPlace * { return nullptr; }},
        operand);
    if (placeOperand != nullptr) {
      const PlaceValue place = lowerPlace(*placeOperand);
      if (!typesCompatible(place.type, parameterType, span))
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                 "pointer argument type disagrees with mut parameter");
      return Value{parameterType, "ptr", place.pointer};
    }
    Value value = lowerOperand(operand, span);
    if (!typesCompatible(value.type, parameterType, span))
      diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
               "materialized pointer argument type disagrees with parameter");
    const std::string spillType = llvmType(parameterType, span);
    const std::string spill = temporary();
    *body_ << "  " << spill << " = alloca " << spillType << "\n";
    *body_ << "  store " << spillType << ' ' << value.expression << ", ptr "
           << spill << "\n";
    return Value{parameterType, "ptr", spill};
  }

  void lowerCall(const MirCallTerminator &call, const SourceSpan &span) {
    if (call.cleanup && !options_.abortOnPanic)
      diagnose(LlvmLoweringDiagnosticCode::UnsupportedUnwind, span,
               "call cleanup needs personality, exception payload, and "
               "resume semantics absent from MirTerminator");
    const Callee callee = lowerCallee(call.callee, span);
    if (callee.directFunction != nullptr &&
        callee.directFunction->isInterfaceMethod) {
      if (lowerInterfaceDispatch(call, callee, span))
        return;
    }
    std::vector<HirTypeId> parameterTypes;
    HirTypeId returnType;
    if (callee.directFunction != nullptr) {
      for (const auto &parameter : callee.directFunction->parameters)
        parameterTypes.push_back(parameter.type);
      returnType = callee.directFunction->returnType;
    } else if (callee.indirectType != nullptr) {
      parameterTypes = callee.indirectType->parameters;
      returnType = callee.indirectType->result;
      if (callee.indirectType->variadic)
        diagnose(LlvmLoweringDiagnosticCode::InvalidFunctionInterface, span,
                 "variadic indirect calls do not have a stage0 ABI lowering");
    }
    if (parameterTypes.size() != call.arguments.size())
      diagnose(LlvmLoweringDiagnosticCode::InvalidFunctionInterface, span,
               "call argument count disagrees with function interface");
    std::vector<Value> arguments;
    arguments.reserve(call.arguments.size());
    for (std::size_t index = 0; index < call.arguments.size(); ++index) {
      if (callee.directFunction != nullptr && index < parameterTypes.size() &&
          isDynInterfaceType(parameterTypes[index])) {
        arguments.push_back(lowerDynArgument(
            *callee.directFunction, index, call.arguments[index], span));
      } else if (callee.directFunction != nullptr &&
                 parameterUsesPointerAbi(*callee.directFunction, index)) {
        arguments.push_back(lowerPointerArgument(
            call.arguments[index],
            index < parameterTypes.size() ? parameterTypes[index] : HirTypeId{},
            span));
      } else {
        arguments.push_back(lowerOperand(call.arguments[index], span));
        if (callee.directFunction != nullptr &&
            index < callee.directFunction->parameters.size() &&
            callee.directFunction->parameters[index].access == AccessMode::Move)
          poisonTransferredOperand(call.arguments[index]);
      }
    }
    for (std::size_t index = 0;
         index < std::min(arguments.size(), parameterTypes.size()); ++index) {
      const bool functionPointerArgument =
          index < call.arguments.size() &&
          std::holds_alternative<MirFunctionOperand>(call.arguments[index]);
      if (functionPointerArgument &&
          llvmType(parameterTypes[index], span) == "ptr")
        continue;
      if (!typesCompatible(arguments[index].type, parameterTypes[index], span))
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                 "call argument type disagrees with function interface");
    }
    const bool borrowReturn =
        callee.directFunction != nullptr &&
        callee.directFunction->returnMode != HirReturnMode::Owned;
    const bool mutableBorrowReturn =
        callee.directFunction != nullptr &&
        callee.directFunction->returnMode == HirReturnMode::MutableBorrow;
    const std::string resultType =
        borrowReturn ? std::string("ptr")
                     : llvmType(returnType, span, true);
    const bool returnsVoid = resultType == "void";
    std::string result;
    if (!returnsVoid)
      result = temporary();
    *body_ << "  ";
    if (!returnsVoid)
      *body_ << result << " = ";
    *body_ << "call " << resultType << ' ' << callee.name << '(';
    for (std::size_t index = 0; index < arguments.size(); ++index) {
      if (index != 0)
        *body_ << ", ";
      *body_ << arguments[index].llvmType << ' ' << arguments[index].expression;
    }
    *body_ << ")\n";
    if (call.destination) {
      const auto *destinationLocal =
          currentFunction_->find(call.destination->local);
      const bool neverDestination =
          destinationLocal != nullptr &&
          isNever(destinationLocal->type, span);
      const bool aliasDestination =
          borrowReturn && !returnsVoid && destinationLocal != nullptr &&
          borrowAliasLocals_.contains(destinationLocal->id.value) &&
          call.destination->projections.empty();
      if (aliasDestination)
        *body_ << "  store ptr " << result << ", ptr %local."
               << destinationLocal->id.value << "\n";
      if (!((returnsVoid && neverDestination) || aliasDestination)) {
        const auto destination = lowerPlace(*call.destination);
        if (returnsVoid) {
          if (!isUnit(destination.type, span))
            diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                     "void call has a non-Unit destination");
          *body_ << "  store {} zeroinitializer, ptr " << destination.pointer
                 << "\n";
        } else {
          if (!typesCompatible(destination.type, returnType, span))
            diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                     "call destination type disagrees with return type");
          if (borrowReturn && destination.llvmType != "ptr") {
            const std::string value = temporary();
            *body_ << "  " << value << " = load " << destination.llvmType
                   << ", ptr " << result << "\n";
            *body_ << "  store " << destination.llvmType << ' ' << value
                   << ", ptr " << destination.pointer << "\n";
          } else {
            *body_ << "  store " << resultType << ' ' << result << ", ptr "
                   << destination.pointer << "\n";
          }
        }
      }
    } else if (!returnsVoid) {
      diagnose(LlvmLoweringDiagnosticCode::InvalidFunctionInterface, span,
               "non-void call result has no MIR destination");
    }
    *body_ << "  br label %" << blockName(call.next.target) << "\n";
  }

  std::string switchConstant(const HirConstValue &value,
                             const SourceSpan &span) {
    return std::visit(
        Overloaded{[&](const HirUnitValue &) -> std::string {
                     diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                              "Unit cannot be a switch discriminant");
                     return "0";
                   },
                   [&](const HirNullValue &) -> std::string {
                     diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                              "null cannot be a switch-int case");
                     return "0";
                   },
                   [](bool item) -> std::string { return item ? "1" : "0"; },
                   [](std::int64_t item) -> std::string {
                     return std::to_string(item);
                   },
                   [](std::uint64_t item) -> std::string {
                     return std::to_string(item);
                   },
                   [&](double) -> std::string {
                     diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                              "floating point switch is not switch-int");
                     return "0";
                   },
                   [](char32_t item) -> std::string {
                     return std::to_string(static_cast<std::uint32_t>(item));
                   },
                   [&](const std::string &) -> std::string {
                     diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                              "String cannot be a switch-int case");
                     return "0";
                   }},
        value);
  }

  void lowerTerminator(const MirTerminator &terminator, bool cleanupBlock) {
    std::visit(
        Overloaded{
            [&](const MirGotoTerminator &value) {
              *body_ << "  br label %" << blockName(value.target.target)
                     << "\n";
            },
            [&](const MirSwitchIntTerminator &value) {
              Value discriminant =
                  lowerOperand(value.discriminant, terminator.span);
              if (!isInteger(discriminant.type, terminator.span))
                diagnose(LlvmLoweringDiagnosticCode::TypeMismatch,
                         terminator.span,
                         "switch-int discriminant is not an integer scalar");
              *body_ << "  switch " << discriminant.llvmType << ' '
                     << discriminant.expression << ", label %"
                     << blockName(value.otherwise.target) << " [\n";
              for (const auto &target : value.targets)
                *body_ << "    " << discriminant.llvmType << ' '
                       << switchConstant(target.value, terminator.span)
                       << ", label %" << blockName(target.target.target)
                       << "\n";
              *body_ << "  ]\n";
            },
            [&](const MirCallTerminator &value) {
              lowerCall(value, terminator.span);
            },
            [&](const MirReturnTerminator &) {
              if (cleanupBlock)
                diagnose(LlvmLoweringDiagnosticCode::UnsupportedUnwind,
                         terminator.span,
                         "cleanup return cannot preserve an active exception");
              const auto returnLocal = std::find_if(
                  currentFunction_->locals.begin(),
                  currentFunction_->locals.end(), [](const MirLocal &local) {
                    return local.kind == MirLocalKind::Return;
                  });
              if (returnLocal == currentFunction_->locals.end())
                return;
              if (isNever(returnLocal->type, terminator.span)) {
                *body_ << "  unreachable\n";
              } else if (borrowReturnLocal_ &&
                         returnLocal->id == *borrowReturnLocal_) {
                const std::string result = temporary();
                *body_ << "  " << result << " = load ptr, ptr %local."
                       << returnLocal->id.value << "\n"
                       << "  ret ptr " << result << "\n";
              } else if (isUnit(returnLocal->type, terminator.span)) {
                *body_ << "  ret void\n";
              } else {
                const std::string type =
                    llvmType(returnLocal->type, terminator.span);
                const std::string result = temporary();
                *body_ << "  " << result << " = load " << type
                       << ", ptr %local." << returnLocal->id.value << "\n"
                       << "  ret " << type << ' ' << result << "\n";
              }
            },
            [&](const MirDropTerminator &value) {
              const auto *dropLocal =
                  currentFunction_->find(value.place.local);
              if (dropLocal != nullptr &&
                  dropLocal->kind == MirLocalKind::Parameter) {
                // Read-only container parameters are borrowed views of the
                // caller's storage; the caller owns the drop.
                *body_ << "  br label %" << blockName(value.next.target)
                       << "\n";
                return;
              }
              const auto place = lowerPlace(value.place);
              const WrapperKind wrapper = wrapperKindOf(place.type);
              if (wrapper == WrapperKind::Box) {
                ensureDeclaration("@zeno_stage0_box_drop",
                                  "declare void @zeno_stage0_box_drop(ptr)");
                *body_ << "  call void @zeno_stage0_box_drop(ptr "
                       << place.pointer << ")\n";
              } else if (wrapper == WrapperKind::Shared) {
                ensureDeclaration(
                    "@zeno_stage0_allocator_deallocate",
                    "declare void @zeno_stage0_allocator_deallocate(ptr, i64, "
                    "i64)");
                const auto inner = wrapperInnerType(place.type);
                const std::string blockLlvm =
                    inner ? ("{ i64, " + llvmType(*inner, terminator.span) + " }")
                          : std::string("{ i64 }");
                const std::string blockSize = llvmSizeOfExpr(blockLlvm);
                const std::string blockAlignment = llvmAlignOfExpr(blockLlvm);
                const std::string block = temporary();
                const std::string isNull = temporary();
                const std::string old = temporary();
                const std::string last = temporary();
                const std::string freeBlock =
                    "zeno.drop.free." + std::to_string(failureCounter_++);
                const std::string decrementBlock =
                    "zeno.drop.dec." + std::to_string(failureCounter_++);
                const std::string doneBlock =
                    "zeno.drop.done." + std::to_string(failureCounter_++);
                *body_ << "  " << block << " = load ptr, ptr " << place.pointer
                       << "\n  " << isNull << " = icmp eq ptr " << block
                       << ", null\n  br i1 " << isNull << ", label %"
                       << doneBlock << ", label %" << decrementBlock << "\n"
                       << decrementBlock << ":\n  " << old
                       << " = atomicrmw sub ptr " << block
                       << ", i64 1 monotonic\n  " << last
                       << " = icmp eq i64 " << old << ", 1\n  br i1 " << last
                       << ", label %" << freeBlock << ", label %" << doneBlock
                       << "\n" << freeBlock << ":\n"
                       << "  call void @zeno_stage0_allocator_deallocate(ptr "
                       << block << ", i64 " << blockSize << ", i64 "
                       << blockAlignment << ")\n  br label %" << doneBlock
                       << "\n" << doneBlock << ":\n";
              } else if (wrapper == WrapperKind::MutexGuard) {
                ensureDeclaration(
                    "@zeno_stage0_mutex_unlock",
                    "declare i32 @zeno_stage0_mutex_unlock(ptr)");
                const std::string mutexSlot = temporary();
                *body_ << "  " << mutexSlot
                       << " = getelementptr inbounds { ptr, ptr }, ptr "
                       << place.pointer << ", i32 0, i32 0\n";
                const std::string mutex = temporary();
                *body_ << "  " << mutex << " = load ptr, ptr " << mutexSlot
                       << "\n";
                const std::string status = temporary();
                *body_ << "  " << status
                       << " = call i32 @zeno_stage0_mutex_unlock(ptr " << mutex
                       << ")\n";
              } else if (wrapper == WrapperKind::Mutex) {
                ensureDeclaration(
                    "@zeno_stage0_mutex_destroy",
                    "declare i32 @zeno_stage0_mutex_destroy(ptr)");
                const std::string mutex = temporary();
                *body_ << "  " << mutex << " = load ptr, ptr " << place.pointer
                       << "\n";
                const std::string status = temporary();
                *body_ << "  " << status
                       << " = call i32 @zeno_stage0_mutex_destroy(ptr " << mutex
                       << ")\n";
              } else if (isStringBufferType(place.type)) {
                ensureDeclaration(
                    "@zeno_stage0_string_buffer_drop",
                    "declare void @zeno_stage0_string_buffer_drop(ptr)");
                *body_ << "  call void @zeno_stage0_string_buffer_drop(ptr "
                       << place.pointer << ")\n";
              } else if (isVectorType(place.type)) {
                ensureDeclaration("@zeno_stage0_vector_drop",
                                  "declare void @zeno_stage0_vector_drop(ptr)");
                *body_ << "  call void @zeno_stage0_vector_drop(ptr "
                       << place.pointer << ")\n";
              } else if (isHashMapType(place.type)) {
                ensureDeclaration("@zeno_stage0_hash_map_drop",
                                  "declare void @zeno_stage0_hash_map_drop(ptr)");
                *body_ << "  call void @zeno_stage0_hash_map_drop(ptr "
                       << place.pointer << ")\n";
              } else if (isArenaAllocatorType(place.type)) {
                ensureDeclaration(
                    "@zeno_stage0_allocator_deallocate",
                    "declare void @zeno_stage0_allocator_deallocate(ptr, i64, "
                    "i64)");
                const std::string state = temporary();
                const std::string isNull = temporary();
                const std::string freeBlock =
                    "zeno.arena.drop.free." +
                    std::to_string(failureCounter_++);
                const std::string doneBlock =
                    "zeno.arena.drop.done." +
                    std::to_string(failureCounter_++);
                *body_ << "  " << state << " = load ptr, ptr " << place.pointer
                       << "\n  " << isNull << " = icmp eq ptr " << state
                       << ", null\n  br i1 " << isNull << ", label %"
                       << doneBlock << ", label %" << freeBlock << "\n"
                       << freeBlock << ":\n";
                const std::string bufSlot = temporary();
                const std::string buf = temporary();
                const std::string capSlot = temporary();
                const std::string cap = temporary();
                const std::string capZero = temporary();
                const std::string freeSize = temporary();
                *body_ << "  " << bufSlot
                       << " = getelementptr inbounds { ptr, i64, i64 }, ptr "
                       << state << ", i32 0, i32 0\n  " << buf
                       << " = load ptr, ptr " << bufSlot << "\n  " << capSlot
                       << " = getelementptr inbounds { ptr, i64, i64 }, ptr "
                       << state << ", i32 0, i32 1\n  " << cap
                       << " = load i64, ptr " << capSlot << "\n  " << capZero
                       << " = icmp eq i64 " << cap << ", 0\n  " << freeSize
                       << " = select i1 " << capZero << ", i64 1, i64 " << cap
                       << "\n  call void @zeno_stage0_allocator_deallocate(ptr "
                       << buf << ", i64 " << freeSize
                       << ", i64 8)\n  call void "
                          "@zeno_stage0_allocator_deallocate(ptr "
                       << state << ", i64 24, i64 8)\n  br label %" << doneBlock
                       << "\n" << doneBlock << ":\n";
              } else if (!isTriviallyDroppable(place.type, terminator.span)) {
                diagnose(LlvmLoweringDiagnosticCode::UnsupportedOperation,
                         terminator.span,
                         "drop glue is absent for this MIR place type");
              }
              *body_ << "  br label %" << blockName(value.next.target) << "\n";
            },
            [&](const MirPanicTerminator &panic) {
              (void)panic;
              ensureDeclaration("@llvm.trap", "declare void @llvm.trap()");
              *body_ << "  call void @llvm.trap()\n";
              *body_ << "  unreachable\n";
            },
            [&](const MirUnreachableTerminator &) {
              *body_ << "  unreachable\n";
            }},
        terminator.payload);
  }

  bool isTriviallyDroppable(HirTypeId id, const SourceSpan &span,
                            std::set<std::uint32_t> *active = nullptr) {
    std::set<std::uint32_t> owned;
    if (active == nullptr)
      active = &owned;
    if (!active->insert(id.value).second)
      return true;
    const auto *node = typeNode(id, span);
    if (node == nullptr)
      return false;
    const bool result = std::visit(
        Overloaded{
            [](const HirPrimitiveType &) { return true; },
            [&](const HirTupleType &) { return true; },
            [&](const HirArrayType &) { return true; },
            [&](const HirNamedType &named) {
              if (const auto *declaration =
                      module_.hir.find(named.declaration);
                  declaration != nullptr &&
                  std::holds_alternative<HirTypeAliasDeclaration>(
                      declaration->payload)) {
                if (const auto *alias =
                        std::get_if<HirTypeAliasDeclaration>(
                            &declaration->payload))
                  return isTriviallyDroppable(alias->target, span, active);
              }
              const auto role = builtinRoleOf(id);
              if (isSliceRole(role))
                return true;
              if (role == HirBuiltinTypeRole::String ||
                  role == HirBuiltinTypeRole::Vec ||
                  role == HirBuiltinTypeRole::Buffer ||
                  role == HirBuiltinTypeRole::Map || isStringBufferType(id) ||
                  isVectorType(id) || isHashMapType(id) ||
                  isArenaAllocatorType(id))
                return false;
              if (role == HirBuiltinTypeRole::Box ||
                  role == HirBuiltinTypeRole::Shared ||
                  role == HirBuiltinTypeRole::MutexGuard ||
                  role == HirBuiltinTypeRole::Mutex)
                return false;
              const auto tagged = taggedEnumKind(id);
              if (tagged != TaggedEnumKind::None)
                return true;
              const auto *declaration = module_.hir.find(named.declaration);
              if (declaration == nullptr)
                return false;
              if (const auto *structure =
                      std::get_if<HirStructDeclaration>(
                          &declaration->payload)) {
                (void)structure;
                return true;
              }
              if (std::holds_alternative<HirEnumDeclaration>(
                      declaration->payload))
                return true;
              return false;
            },
            [](const HirReferenceType &) { return true; },
            [](const HirFunctionType &) { return true; },
            [](const HirSliceType &) { return true; },
            [](const HirInferredType &) { return false; }},
        node->payload);
    active->erase(id.value);
    return result;
  }

  void lowerFunction(const MirFunction &function) {
    currentFunction_ = &function;
    currentHirFunction_ = module_.hir.find(function.hirFunction);
    if (currentHirFunction_ == nullptr) {
      diagnose(LlvmLoweringDiagnosticCode::InvalidFunctionInterface,
               function.span,
               "MIR function has no HIR interface after verification");
      currentFunction_ = nullptr;
      return;
    }
    validateFunctionInterface(*currentHirFunction_);
    if (currentHirFunction_->isExtern) {
      diagnose(LlvmLoweringDiagnosticCode::InvalidFunctionInterface,
               function.span, "extern HIR function cannot have a MIR body");
      currentFunction_ = nullptr;
      currentHirFunction_ = nullptr;
      return;
    }
    std::ostringstream functionBody;
    body_ = &functionBody;
    temporary_ = 0;
    failureCounter_ = 0;
    pendingFailures_.clear();
    borrowReturnLocal_.reset();
    borrowAliasLocals_.clear();
    pendingAliasBindingLocal_.reset();
    for (const auto &local : function.locals) {
      if (local.kind == MirLocalKind::Return &&
          currentHirFunction_->returnMode != HirReturnMode::Owned)
        borrowReturnLocal_ = local.id;
    }
    const bool privateHelper =
        currentHirFunction_->name.starts_with("__zeno_") &&
        !currentHirFunction_->name.starts_with("__zeno_example_") &&
        !isExportedFunction(*currentHirFunction_) &&
        currentHirFunction_->abi == HirAbi::Zeno;
    const bool linkonceHelper =
        currentHirFunction_->name.find(".inl.") != std::string::npos ||
        currentHirFunction_->name.find("$mono$") != std::string::npos;
    functionBody << (privateHelper
                         ? "define private "
                         : (linkonceHelper ? "define linkonce_odr "
                                           : "define "))
                 << functionSignature(*currentHirFunction_, true)
                 << " {\nentry:\n";
    indirectParameterLocals_.clear();
    std::vector<const MirLocal *> parameters;
    for (const auto &local : function.locals) {
      if (local.kind == MirLocalKind::Parameter)
        parameters.push_back(&local);
    }
    if (parameters.size() != currentHirFunction_->parameters.size())
      diagnose(LlvmLoweringDiagnosticCode::InvalidFunctionInterface,
               function.span,
               "MIR parameter locals disagree with HIR function interface");
    for (std::size_t index = 0;
         index <
         std::min(parameters.size(), currentHirFunction_->parameters.size());
         ++index) {
      if (parameterUsesPointerAbi(*currentHirFunction_, index))
        indirectParameterLocals_[parameters[index]->id.value] =
            "%arg" + std::to_string(index);
    }
    for (const auto &local : function.locals) {
      if (isNever(local.type, local.span))
        continue;
      if (local.kind == MirLocalKind::Parameter &&
          indirectParameterLocals_.contains(local.id.value))
        continue;
      const bool aliasLocal = isBorrowAliasLocal(local, local.span);
      if (aliasLocal)
        borrowAliasLocals_.insert(local.id.value);
      const std::string allocationType =
          (borrowReturnLocal_ && local.id == *borrowReturnLocal_) || aliasLocal
              ? std::string("ptr")
              : llvmType(local.type, local.span);
      functionBody << "  %local." << local.id.value << " = alloca "
                   << allocationType << "\n";
      if (aliasLocal)
        functionBody << "  store ptr null, ptr %local." << local.id.value
                     << "\n";
    }
    for (const auto &flag : function.dropFlags)
      functionBody << "  %dropflag." << flag.id.value << " = alloca i1\n"
                   << "  store i1 " << (flag.initiallySet ? "true" : "false")
                   << ", ptr %dropflag." << flag.id.value << "\n";

    for (std::size_t index = 0;
         index <
         std::min(parameters.size(), currentHirFunction_->parameters.size());
         ++index) {
      if (parameters[index]->type !=
          currentHirFunction_->parameters[index].type)
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch,
                 parameters[index]->span,
                 "MIR parameter local type disagrees with HIR parameter");
      if (indirectParameterLocals_.contains(parameters[index]->id.value))
        continue;
      functionBody << "  store "
                   << llvmType(parameters[index]->type, parameters[index]->span)
                   << " %arg" << index << ", ptr %local."
                   << parameters[index]->id.value << "\n";
    }
    functionBody << "  br label %" << blockName(function.entry) << "\n\n";

    for (const auto &block : function.blocks) {
      pendingAliasBindingLocal_.reset();
      functionBody << blockName(block.id) << ":\n";
      for (const auto &statement : block.statements)
        lowerStatement(statement);
      lowerTerminator(block.terminator, block.isCleanup);
      functionBody << '\n';
    }
    for (const auto &failure : pendingFailures_) {
      ensureDeclaration("@llvm.trap", "declare void @llvm.trap()");
      (void)failure.message;
      (void)failure.span;
      functionBody << failure.label << ":\n";
      functionBody << "  call void @llvm.trap()\n  unreachable\n\n";
    }
    functionBody << "}\n\n";
    functions_ << functionBody.str();
    body_ = nullptr;
    borrowReturnLocal_.reset();
    borrowAliasLocals_.clear();
    pendingAliasBindingLocal_.reset();
    indirectParameterLocals_.clear();
    currentFunction_ = nullptr;
    currentHirFunction_ = nullptr;
  }

  void emitNativeMainWrapper() {
    if (zenoEntry_ == nullptr)
      return;
    if (!zenoEntry_->parameters.empty())
      diagnose(LlvmLoweringDiagnosticCode::InvalidFunctionInterface,
               zenoEntry_->span,
               "Zeno main entry point must not declare parameters");
    ensureDeclaration("@zeno_stage0_env_init",
                      "declare void @zeno_stage0_env_init(i32, ptr)");
    const std::string returnType =
        llvmType(zenoEntry_->returnType, zenoEntry_->span, true);
    std::ostringstream wrapper;
    wrapper << "define i32 @main(i32 %argc, ptr %argv) {\nentry:\n"
            << "  call void @zeno_stage0_env_init(i32 %argc, ptr %argv)\n";
    if (returnType == "void") {
      wrapper << "  call void " << functionName(*zenoEntry_) << "()\n"
              << "  ret i32 0\n";
    } else {
      wrapper << "  %zeno.result = call " << returnType << ' '
              << functionName(*zenoEntry_) << "()\n";
      if (returnType == "i32") {
        wrapper << "  ret i32 %zeno.result\n";
      } else if (returnType == "i1") {
        wrapper << "  %zeno.exit = zext i1 %zeno.result to i32\n"
                << "  ret i32 %zeno.exit\n";
      } else if (returnType == "i8" || returnType == "i16") {
        wrapper << "  %zeno.exit = zext " << returnType << " %zeno.result to "
                << "i32\n  ret i32 %zeno.exit\n";
      } else if (returnType == "i64") {
        wrapper << "  %zeno.exit = trunc i64 %zeno.result to i32\n"
                << "  ret i32 %zeno.exit\n";
      } else {
        wrapper << "  ret i32 0\n";
      }
    }
    wrapper << "}\n\n";
    functions_ << wrapper.str();
  }
};

} // namespace

LlvmLoweringResult lowerSemanticMirToLlvmIr(const SemanticIrModule &module,
                                            const LlvmLoweringOptions &options) {
  const SemanticIrVerification verification = verifySemanticIr(module);
  if (!verification.accepted()) {
    LlvmLoweringResult result;
    result.diagnostics.reserve(verification.issues.size());
    for (const auto &issue : verification.issues) {
      result.diagnostics.push_back(
          {LlvmLoweringDiagnosticCode::SemanticIrRejected, issue.span,
           std::nullopt,
           "semantic IR verification rejected LLVM lowering: " +
               issue.message});
    }
    return result;
  }
  return ModuleLowerer(module, options).lower();
}

LlvmLoweringResult lowerSemanticMirToLlvmIr(const SemanticIrModule &module) {
  return lowerSemanticMirToLlvmIr(module, LlvmLoweringOptions{});
}

LlvmLoweringResult lowerMirToLlvmIr(const SemanticIrModule &module) {
  return lowerSemanticMirToLlvmIr(module);
}

LlvmLoweringResult lowerMirToLlvmIr(const MirModule &module) {
  LlvmLoweringResult result;
  result.diagnostics.push_back(
      {LlvmLoweringDiagnosticCode::MissingSemanticContext, module.span,
       std::nullopt,
       "bare MirModule cannot be lowered: SemanticIrModule is required for "
       "HIR type layout and accepted verifySemanticIr evidence"});
  return result;
}

} // namespace zeno::stage0::semantic
