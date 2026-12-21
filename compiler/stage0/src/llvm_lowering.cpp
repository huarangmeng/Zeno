#include "llvm_lowering.h"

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
    emitTypeDefinitions();
    emitExternalDeclarations();
    for (const auto &function : module_.mir.functions)
      lowerFunction(function);
    emitNativeMainWrapper();

    LlvmLoweringResult result;
    result.diagnostics = std::move(diagnostics_);
    if (result.diagnostics.empty()) {
      std::ostringstream complete;
      complete << "; Zeno verified semantic MIR, LLVM 21 compatible\n"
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

  std::string functionName(const HirFunction &function) {
    // A bridge publishes its own wrapper and calls the internal symbol.
    if (function.abi == HirAbi::C && function.exportedSymbol)
      return llvmName(*function.exportedSymbol);
    if (&function == zenoEntry_)
      return llvmName("zeno.main");
    return llvmName(function.name);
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
      const std::string name = leafName(declaration->name);
      if (name == "Text")
        return HirBuiltinTypeRole::Text;
      if (name == "Slice")
        return HirBuiltinTypeRole::Slice;
      if (name == "MutSlice")
        return HirBuiltinTypeRole::MutSlice;
      if (name == "Box")
        return HirBuiltinTypeRole::Box;
      if (name == "Shared")
        return HirBuiltinTypeRole::Shared;
      if (name == "MutexGuard")
        return HirBuiltinTypeRole::MutexGuard;
      if (name == "Mutex")
        return HirBuiltinTypeRole::Mutex;
      if (name == "Option")
        return HirBuiltinTypeRole::Option;
      if (name == "Result")
        return HirBuiltinTypeRole::Result;
    }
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
              std::uint64_t maxSize = 0;
              std::uint64_t maxAlign = 4;
              for (const auto &variant : enumeration->variants) {
                std::uint64_t offset = 0;
                std::uint64_t alignment = 1;
                for (const auto &field : variant.fields) {
                  const auto [size, align] =
                      typeSizeAlign(field.type, span, active);
                  alignment = std::max(alignment, align);
                  offset = alignUp(offset, align) + size;
                }
                maxSize = std::max(maxSize, offset);
                maxAlign = std::max(maxAlign, alignment);
              }
              const std::uint64_t size =
                  alignUp(4 + alignUp(maxSize, maxAlign), maxAlign);
              return finish({size, maxAlign});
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
      if (isSliceRole(role) || role == HirBuiltinTypeRole::Box ||
          role == HirBuiltinTypeRole::Shared ||
          role == HirBuiltinTypeRole::MutexGuard ||
          role == HirBuiltinTypeRole::Mutex)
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
      out << llvmType(function.parameters[index].type,
                      function.parameters[index].span);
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

  bool emitBuiltinExternalShim(const HirFunction &function) {
    const std::string &name = function.name;
    const std::string sym = functionName(function);
    const std::string retType =
        llvmType(function.returnType, function.span, true);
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
          const auto [size, align] =
              typeSizeAlign(function.parameters[0].type, function.span);
          ensureDeclaration(
              "@zeno_stage0_allocator_allocate",
              "declare ptr @zeno_stage0_allocator_allocate(i64, i64)");
          functions_ << "  %buf = call ptr @zeno_stage0_allocator_allocate(i64 "
                     << std::max<std::uint64_t>(1, size) << ", i64 "
                     << std::max<std::uint64_t>(1, align) << ")\n"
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
          if (options_.abortOnPanic && emitBuiltinExternalShim(function))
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

  PlaceValue lowerPlace(const MirPlace &place) {
    const auto *base = local(place.local, place.span);
    if (base == nullptr)
      return {{}, "i8", "null"};
    std::string baseLlvmType = llvmType(base->type, place.span);
    if (borrowReturnLocal_ && place.local == *borrowReturnLocal_)
      baseLlvmType = "ptr";
    PlaceValue result{base->type, baseLlvmType,
                      "%local." + std::to_string(place.local.value)};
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
                  if (field.type.valid() && result.type != field.type)
                    diagnose(LlvmLoweringDiagnosticCode::TypeMismatch,
                             place.span,
                             "wrapper projection type disagrees with field");
                  return;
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
                       << ", ptr %local." << index.index.value << "\n";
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
                                (variantName.empty() && downcast.variantIndex == 0)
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
              requirePrimitive(HirPrimitiveKind::Unit, "Unit");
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
      const auto [size, align] = typeSizeAlign(resolvedType, span);
      (void)align;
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
             << aR << ", i64 " << size << ")\n"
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
        const auto [size, align] = typeSizeAlign(resolvedType, span);
        (void)align;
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
               << aR << ", i64 " << size << ")\n"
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
        const auto [size, alignment] = typeSizeAlign(*inner, span);
        const std::string boxStorage = temporary();
        *body_ << "  " << boxStorage << " = alloca " << aggregateType << "\n";
        *body_ << "  store " << aggregateType << " zeroinitializer, ptr "
               << boxStorage << "\n";
        const std::string status = temporary();
        *body_ << "  " << status
               << " = call i32 @zeno_stage0_box_init_copy_default(ptr "
               << boxStorage << ", ptr " << valueStorage << ", i64 " << size
               << ", i64 " << alignment << ")\n";
        const std::string loaded = temporary();
        *body_ << "  " << loaded << " = load " << aggregateType << ", ptr "
               << boxStorage << "\n";
        return {target, aggregateType, loaded};
      }
      if (wrapper == WrapperKind::Shared) {
        ensureDeclaration(
            "@zeno_stage0_allocator_allocate",
            "declare ptr @zeno_stage0_allocator_allocate(i64, i64)");
        const auto [size, alignment] = typeSizeAlign(*inner, span);
        const std::uint64_t blockAlignment = std::max<std::uint64_t>(8, alignment);
        const std::uint64_t valueOffset = alignUp(8, alignment);
        const std::uint64_t blockSize =
            alignUp(valueOffset + size, blockAlignment);
        const std::string block = temporary();
        *body_ << "  " << block
               << " = call ptr @zeno_stage0_allocator_allocate(i64 "
               << blockSize << ", i64 " << blockAlignment << ")\n";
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
    std::visit(
        Overloaded{[&](const MirAssignStatement &assign) {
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
                   },
                   [](const MirStorageLiveStatement &) {},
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

  void lowerCall(const MirCallTerminator &call, const SourceSpan &span) {
    if (call.cleanup && !options_.abortOnPanic)
      diagnose(LlvmLoweringDiagnosticCode::UnsupportedUnwind, span,
               "call cleanup needs personality, exception payload, and "
               "resume semantics absent from MirTerminator");
    const Callee callee = lowerCallee(call.callee, span);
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
    for (const auto &argument : call.arguments)
      arguments.push_back(lowerOperand(argument, span));
    for (std::size_t index = 0;
         index < std::min(arguments.size(), parameterTypes.size()); ++index) {
      if (!typesCompatible(arguments[index].type, parameterTypes[index], span))
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch, span,
                 "call argument type disagrees with function interface");
    }
    const bool borrowReturn =
        callee.directFunction != nullptr &&
        callee.directFunction->returnMode != HirReturnMode::Owned;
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
                const auto [size, alignment] =
                    inner ? typeSizeAlign(*inner, terminator.span)
                          : std::pair<std::uint64_t, std::uint64_t>{0, 1};
                const std::uint64_t blockAlignment =
                    std::max<std::uint64_t>(8, alignment);
                const std::uint64_t valueOffset = alignUp(8, alignment);
                const std::uint64_t blockSize =
                    alignUp(valueOffset + size, blockAlignment);
                const std::string block = temporary();
                *body_ << "  " << block << " = load ptr, ptr " << place.pointer
                       << "\n";
                const std::string old = temporary();
                *body_ << "  " << old
                       << " = atomicrmw sub ptr " << block
                       << ", i64 1 monotonic\n";
                const std::string last = temporary();
                *body_ << "  " << last << " = icmp eq i64 " << old << ", 1\n";
                const std::string freeBlock =
                    "zeno.drop.free." + std::to_string(failureCounter_++);
                const std::string doneBlock =
                    "zeno.drop.done." + std::to_string(failureCounter_++);
                *body_ << "  br i1 " << last << ", label %" << freeBlock
                       << ", label %" << doneBlock << "\n";
                *body_ << freeBlock << ":\n";
                *body_ << "  call void @zeno_stage0_allocator_deallocate(ptr "
                       << block << ", i64 " << blockSize << ", i64 "
                       << blockAlignment << ")\n";
                *body_ << "  br label %" << doneBlock << "\n";
                *body_ << doneBlock << ":\n";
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
            [&](const HirTupleType &tuple) {
              return std::all_of(tuple.elements.begin(), tuple.elements.end(),
                                 [&](HirTypeId element) {
                                   return isTriviallyDroppable(element, span,
                                                               active);
                                 });
            },
            [&](const HirArrayType &array) {
              return isTriviallyDroppable(array.element, span, active);
            },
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
              if (role == HirBuiltinTypeRole::Box ||
                  role == HirBuiltinTypeRole::Shared ||
                  role == HirBuiltinTypeRole::MutexGuard ||
                  role == HirBuiltinTypeRole::Mutex)
                return false;
              const auto tagged = taggedEnumKind(id);
              if (tagged != TaggedEnumKind::None) {
                const auto payloads = taggedPayloadTypes(id, tagged);
                return (!payloads.first ||
                        isTriviallyDroppable(*payloads.first, span, active)) &&
                       (tagged != TaggedEnumKind::Result || !payloads.second ||
                        isTriviallyDroppable(*payloads.second, span, active));
              }
              const auto *declaration = module_.hir.find(named.declaration);
              if (declaration == nullptr)
                return false;
              if (const auto *structure =
                      std::get_if<HirStructDeclaration>(
                          &declaration->payload)) {
                return std::all_of(structure->fields.begin(),
                                   structure->fields.end(),
                                   [&](const HirFieldDeclaration &field) {
                                     return isTriviallyDroppable(field.type,
                                                                 span, active);
                                   });
              }
              if (const auto *enumeration =
                      std::get_if<HirEnumDeclaration>(
                          &declaration->payload)) {
                for (const auto &variant : enumeration->variants)
                  for (const auto &field : variant.fields)
                    if (!isTriviallyDroppable(field.type, span, active))
                      return false;
                return true;
              }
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
    for (const auto &local : function.locals) {
      if (local.kind == MirLocalKind::Return &&
          currentHirFunction_->returnMode != HirReturnMode::Owned)
        borrowReturnLocal_ = local.id;
    }
    functionBody << "define " << functionSignature(*currentHirFunction_, true)
                 << " {\nentry:\n";
    for (const auto &local : function.locals) {
      if (local.kind == MirLocalKind::Return && isNever(local.type, local.span))
        continue;
      const std::string allocationType =
          borrowReturnLocal_ && local.id == *borrowReturnLocal_
              ? std::string("ptr")
              : llvmType(local.type, local.span);
      functionBody << "  %local." << local.id.value << " = alloca "
                   << allocationType << "\n";
    }
    for (const auto &flag : function.dropFlags)
      functionBody << "  %dropflag." << flag.id.value << " = alloca i1\n"
                   << "  store i1 " << (flag.initiallySet ? "true" : "false")
                   << ", ptr %dropflag." << flag.id.value << "\n";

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
      if (parameters[index]->type !=
          currentHirFunction_->parameters[index].type)
        diagnose(LlvmLoweringDiagnosticCode::TypeMismatch,
                 parameters[index]->span,
                 "MIR parameter local type disagrees with HIR parameter");
      functionBody << "  store "
                   << llvmType(parameters[index]->type, parameters[index]->span)
                   << " %arg" << index << ", ptr %local."
                   << parameters[index]->id.value << "\n";
    }
    functionBody << "  br label %" << blockName(function.entry) << "\n\n";

    for (const auto &block : function.blocks) {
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
