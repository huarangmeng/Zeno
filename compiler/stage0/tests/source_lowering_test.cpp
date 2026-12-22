#include "../src/parser.h"
#include "../src/source_lowering.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <optional>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

using namespace zeno::stage0;
using namespace zeno::stage0::frontend;
using namespace zeno::stage0::semantic;

template <typename... Ts> struct Overloaded : Ts... {
  using Ts::operator()...;
};
template <typename... Ts> Overloaded(Ts...) -> Overloaded<Ts...>;

const char *kBuiltinStub = R"ZENO(
pub copy enum Ordering { Less, Equal, Greater }
pub copy enum ParseIntError { Empty, InvalidDigit, Overflow }
pub copy enum ParseFloatError { Empty, InvalidSyntax }
pub copy enum Utf8Error { InvalidSequence, UnexpectedEof }
pub copy enum IoError { NotFound, PermissionDenied, AlreadyExists, InvalidInput, InvalidUtf8, Interrupted, Closed, Other }
pub copy enum AllocError { OutOfMemory, InvalidLayout, TooLarge }
pub enum Option<T> { Some(T), None }
pub enum Result<T, E> { Ok(T), Err(E) }
impl<T> Option<T> {
    pub fun okOr<E>(move self, move error: E) -> Result<T, E>
}
pub copy view struct Text {}
pub copy struct GlobalAllocator {}
pub struct String {}
impl String {
    pub fun from(text: Text) -> String
    pub fun withCapacity(capacity: USize) -> String
    pub fun view(self) -> Text
    pub fun asBytes(self) -> Bytes
    pub fun push(mut self, text: Text)
    pub fun clear(mut self)
}
pub copy view struct Slice<T> {}
pub mut view struct MutSlice<T> {}
pub type Bytes = Slice<U8>
pub type MutBytes = MutSlice<U8>
impl<T> Slice<T> {
    pub fun len(self) -> USize
    pub fun get(self, index: USize) -> Option<T>
    pub fun at(self, index: USize) -> T from self
    pub fun slice(self, start: USize, end: USize) -> Slice<T>
    pub fun dropFirst(self, count: USize) -> Slice<T>
    pub fun splitAt(move self, mid: USize) -> (Slice<T>, Slice<T>)
    pub fun startsWith(self, prefix: Slice<T>) -> Bool
    pub fun endsWith(self, suffix: Slice<T>) -> Bool
    pub fun readU16Le(self, index: USize) -> U16
    pub fun readU16Be(self, index: USize) -> U16
    pub fun readU32Le(self, index: USize) -> U32
    pub fun readU32Be(self, index: USize) -> U32
    pub fun readU64Le(self, index: USize) -> U64
    pub fun readU64Be(self, index: USize) -> U64
}
impl<T> MutSlice<T> {
    pub fun len(self) -> USize
    pub fun at(self, index: USize) -> T from self
    pub fun atMut(mut self, index: USize) -> mut T from self
    pub fun sort(mut self)
    pub fun sortBy(mut self, compare: fun(T, T) -> Ordering)
    pub fun reverse(mut self)
    pub fun fill(mut self, value: T)
    pub fun copyFromSlice(mut self, source: Slice<T>)
    pub fun swap(mut self, i: USize, j: USize)
    pub fun get(self, index: USize) -> Option<T>
}
pub struct Array<T, const N: USize> {}
impl<T, const N: USize> Array<T, N> {
    pub fun view(self) -> Slice<T>
    pub fun viewMut(mut self) -> MutSlice<T>
    pub fun len(self) -> USize
}
pub struct Vec<T, A = GlobalAllocator> {}
pub type Buffer = Vec<U8>
impl<T> Vec<T> {
    pub fun empty() -> Vec<T>
    pub fun withCapacity(capacity: USize) -> Vec<T>
}
impl<T, A> Vec<T, A> {
    pub fun withCapacityIn(capacity: USize, move allocator: A) -> Vec<T, A>
    pub fun len(self) -> USize
    pub fun view(self) -> Slice<T>
    pub fun viewMut(mut self) -> MutSlice<T>
    pub fun at(self, index: USize) -> T from self
    pub fun atMut(mut self, index: USize) -> mut T from self
    pub fun get(self, index: USize) -> Option<T>
    pub fun push(mut self, move value: T)
    pub fun pop(mut self) -> Option<T>
    pub fun reserve(mut self, additional: USize)
}
pub struct Map<K, V, A = GlobalAllocator> {}
pub copy struct MapSlot {}
impl<K, V> Map<K, V> {
    pub fun empty() -> Map<K, V>
    pub fun withCapacity(capacity: USize) -> Map<K, V>
}
impl<K, V, A> Map<K, V, A> {
    pub fun len(self) -> USize
    pub fun find<Q>(self, key: Q) -> Option<MapSlot>
    pub fun at(self, slot: MapSlot) -> V from self
    pub fun atMut(mut self, slot: MapSlot) -> mut V from self
    pub fun insert(mut self, move key: K, move value: V) -> Option<V>
    pub fun containsKey<Q>(self, key: Q) -> Bool
}
pub struct Shared<T> {}
impl<T> Shared<T> {
    pub fun new(move value: T) -> Shared<T>
}
pub struct Mutex<T> {}
pub view struct MutexGuard<T> {}
impl<T> Mutex<T> {
    pub fun new(move value: T) -> Mutex<T>
    pub fun lock(self) -> MutexGuard<T>
}
impl<T> MutexGuard<T> {
    pub fun unlock(move guard: MutexGuard<T>)
}
pub struct ArenaAllocator {}
pub copy view struct ArenaRef {}
impl ArenaAllocator {
    pub fun withCapacity(capacity: USize) -> Result<ArenaAllocator, AllocError>
    pub fun handle(self) -> ArenaRef
}
pub struct PathBuf {
    text: String
}
impl PathBuf {
    pub fun from(text: Text) -> PathBuf
    pub fun join(self, segment: Text) -> PathBuf
    pub fun push(mut self, segment: Text)
    pub fun parent(self) -> Option<PathBuf>
    pub fun fileName(self) -> Option<Text>
    pub fun fileStem(self) -> Option<Text>
    pub fun extension(self) -> Option<Text>
    pub fun withExtension(self, ext: Text) -> PathBuf
    pub fun isAbsolute(self) -> Bool
    pub fun normalize(self) -> PathBuf
    pub fun asText(self) -> Text
}
pub copy struct Digest32 {
    pub bytes: Array<U8, 32>
}
pub struct Sha256 {}
impl Sha256 {
    pub fun new() -> Sha256
    pub fun updateText(mut self, text: Text)
    pub fun update(mut self, data: Bytes)
    pub fun digest(data: Bytes) -> Digest32
    pub fun finish(move self) -> Digest32
}
impl Text {
    pub fun len(self) -> USize
    pub fun startsWith(self, prefix: Text) -> Bool
    pub fun endsWith(self, suffix: Text) -> Bool
    pub fun contains(self, needle: Text) -> Bool
    pub fun find(self, needle: Text) -> Option<USize>
    pub fun findByte(self, byte: U8) -> Option<USize>
    pub fun rfindByte(self, byte: U8) -> Option<USize>
    pub fun trim(self) -> Text
    pub fun trimStart(self) -> Text
    pub fun trimEnd(self) -> Text
    pub fun chars(self) -> TextChars
    pub fun lines(self) -> TextLines
    pub fun split(self, separator: Text) -> TextSplit
    pub fun asBytes(self) -> Bytes
    pub fun dropFirst(self, count: USize) -> Text
    pub fun slice(self, start: USize, end: USize) -> Text
    pub fun byteAt(self, index: USize) -> U8
    pub fun isCharBoundary(self, index: USize) -> Bool
}
pub view struct TextChars {}
pub view struct TextLines {}
pub view struct TextSplit {}
impl TextChars {
    pub fun next(mut self) -> Option<Char>
}
impl TextLines {
    pub fun next(mut self) -> Option<Text>
}
impl TextSplit {
    pub fun next(mut self) -> Option<Text>
}
impl Char {
    pub fun isAscii(self) -> Bool
    pub fun isAsciiAlphabetic(self) -> Bool
    pub fun isAsciiUppercase(self) -> Bool
    pub fun isAsciiLowercase(self) -> Bool
    pub fun isAsciiDigit(self) -> Bool
    pub fun isAsciiHexDigit(self) -> Bool
    pub fun isAsciiWhitespace(self) -> Bool
    pub fun lenUtf8(self) -> USize
}
impl I32 {
    pub fun cmp(self, other: I32) -> Ordering
}
impl U64 {
    pub fun cmp(self, other: U64) -> Ordering
}
pub struct Handle {}
pub fun closeBestEffort(move handle: Handle)
pub struct Stdin {}
impl Stdin {
    pub fun read(mut self, move buffer: Buffer) -> (Result<USize, IoError>, Buffer)
}
pub fun println<F>(value: F)
pub fun parseI64(text: Text) -> Result<I64, ParseIntError>
pub fun parseU64(text: Text) -> Result<U64, ParseIntError>
pub fun parseU64Radix(text: Text, radix: U32) -> Result<U64, ParseIntError>
pub fun parseUSize(text: Text) -> Result<USize, ParseIntError>
pub fun parseF64(text: Text) -> Result<F64, ParseFloatError>
pub struct Table<K, V> {}
pub const builtinAnswer: U8 = 42
pub fun builtinDouble(x: U8) -> U8 {
    return x +% x
}
pub fun builtinIdentity<T>(value: T) -> T {
    return value
}
)ZENO";

HirBuiltinTypeRole builtinRoleForName(const std::string &name) {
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
  if (name == "Mutex")
    return HirBuiltinTypeRole::Mutex;
  if (name == "MutexGuard")
    return HirBuiltinTypeRole::MutexGuard;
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

struct PackageBuild {
  ResolvedPackage package;
  bool syntaxAccepted = true;
  std::string error;
};

std::optional<std::pair<ResolvedSymbolKind, std::string>>
itemSymbolInfo(const Item &item) {
  return std::visit(
      Overloaded{
          [](const FunctionDecl &value)
              -> std::optional<std::pair<ResolvedSymbolKind, std::string>> {
            return std::make_pair(ResolvedSymbolKind::Function,
                                  value.signature.name.name);
          },
          [](const RecordDecl &value)
              -> std::optional<std::pair<ResolvedSymbolKind, std::string>> {
            return std::make_pair(ResolvedSymbolKind::Record, value.name.name);
          },
          [](const EnumDecl &value)
              -> std::optional<std::pair<ResolvedSymbolKind, std::string>> {
            return std::make_pair(ResolvedSymbolKind::Enum, value.name.name);
          },
          [](const InterfaceDecl &value)
              -> std::optional<std::pair<ResolvedSymbolKind, std::string>> {
            return std::make_pair(ResolvedSymbolKind::Interface,
                                  value.name.name);
          },
          [](const TypeAliasDecl &value)
              -> std::optional<std::pair<ResolvedSymbolKind, std::string>> {
            return std::make_pair(ResolvedSymbolKind::TypeAlias,
                                  value.name.name);
          },
          [](const ConstantDecl &value)
              -> std::optional<std::pair<ResolvedSymbolKind, std::string>> {
            return std::make_pair(ResolvedSymbolKind::Constant,
                                  value.name.name);
          },
          [](const StaticDecl &value)
              -> std::optional<std::pair<ResolvedSymbolKind, std::string>> {
            return std::make_pair(ResolvedSymbolKind::Static, value.name.name);
          },
          [](const ForeignDecl &value)
              -> std::optional<std::pair<ResolvedSymbolKind, std::string>> {
            return std::make_pair(ResolvedSymbolKind::Function,
                                  value.signature.name.name);
          },
          [](const CompositionDecl &value)
              -> std::optional<std::pair<ResolvedSymbolKind, std::string>> {
            return std::make_pair(ResolvedSymbolKind::Composition,
                                  value.name.name);
          },
          [](const ImplDecl &)
              -> std::optional<std::pair<ResolvedSymbolKind, std::string>> {
            return std::nullopt;
          },
          [](const ExampleDecl &)
              -> std::optional<std::pair<ResolvedSymbolKind, std::string>> {
            return std::nullopt;
          }},
      item.declaration);
}

Visibility itemVisibility(const Item &item) {
  return std::visit(
      Overloaded{[](const FunctionDecl &value) { return value.visibility; },
                 [](const RecordDecl &value) { return value.visibility; },
                 [](const EnumDecl &value) { return value.visibility; },
                 [](const InterfaceDecl &value) { return value.visibility; },
                 [](const TypeAliasDecl &value) { return value.visibility; },
                 [](const ConstantDecl &value) { return value.visibility; },
                 [](const StaticDecl &value) { return value.visibility; },
                 [](const ForeignDecl &value) { return value.visibility; },
                 [](const auto &) { return Visibility::Private; }},
      item.declaration);
}

PackageBuild buildPackage(const std::string &displayPath,
                          const std::string &source) {
  PackageBuild build;
  ParseResult rootParsed = parseSource(displayPath, source);
  ParseResult builtinParsed = parseSource("<builtin>", kBuiltinStub);
  if (!rootParsed.accepted()) {
    build.syntaxAccepted = false;
    build.error = "source syntax diagnostics";
    return build;
  }
  if (!builtinParsed.accepted()) {
    build.syntaxAccepted = false;
    build.error = "builtin stub syntax diagnostics";
    return build;
  }
  auto &package = build.package;
  package.rootPackage = "app";
  LoadedModule rootModule;
  rootModule.id = 0;
  rootModule.packageName = "app";
  rootModule.modulePath = "app.main";
  rootModule.filePath = displayPath;
  rootModule.displayPath = displayPath;
  rootModule.ast = std::move(rootParsed.file);

  LoadedModule builtinModule;
  builtinModule.id = 1;
  builtinModule.packageName = "builtin";
  builtinModule.modulePath = "builtin";
  builtinModule.filePath = "<builtin>";
  builtinModule.displayPath = "<builtin>";
  builtinModule.builtin = true;
  builtinModule.ast = std::move(builtinParsed.file);

  package.modules.push_back(std::move(rootModule));
  package.modules.push_back(std::move(builtinModule));

  auto addSymbol = [&](ResolvedSymbolKind kind, std::uint32_t moduleId,
                       std::size_t itemIndex, const std::string &name,
                       const std::string &qualified,
                       Visibility visibility, TextSpan span,
                       HirBuiltinTypeRole role = HirBuiltinTypeRole::None) {
    ResolvedSymbol symbol;
    symbol.id = static_cast<std::uint32_t>(package.symbols.size());
    symbol.kind = kind;
    symbol.moduleId = moduleId;
    symbol.itemIndex = itemIndex;
    symbol.packageName =
        moduleId == 0 ? "app" : "builtin";
    symbol.qualifiedName = qualified;
    symbol.name = name;
    symbol.visibility = visibility;
    symbol.builtinRole = role;
    symbol.span = span;
    package.symbols.push_back(std::move(symbol));
    return package.symbols.back().id;
  };

  std::unordered_map<std::string, std::uint32_t> rootByName;
  std::unordered_map<std::string, std::uint32_t> builtinByName;
  auto spanOfAst = [](const frontend::SourceSpan &span) {
    TextSpan result;
    result.file = span.file;
    result.begin = {span.begin.offset, span.begin.line, span.begin.column};
    result.end = {span.end.offset, span.end.line, span.end.column};
    return result;
  };

  for (std::size_t itemIndex = 0;
       itemIndex < package.modules[0].ast.items.size(); ++itemIndex) {
    const auto &item = package.modules[0].ast.items[itemIndex];
    const auto info = itemSymbolInfo(item);
    if (!info)
      continue;
    const auto id = addSymbol(info->first, 0, itemIndex, info->second,
                              "app.main." + info->second, itemVisibility(item),
                              spanOfAst(item.span));
    rootByName[info->second] = id;
  }
  for (std::size_t itemIndex = 0;
       itemIndex < package.modules[1].ast.items.size(); ++itemIndex) {
    const auto &item = package.modules[1].ast.items[itemIndex];
    const auto info = itemSymbolInfo(item);
    if (!info)
      continue;
    const auto id = addSymbol(info->first, 1, itemIndex, info->second,
                              "builtin." + info->second,
                              Visibility::Public, spanOfAst(item.span),
                              builtinRoleForName(info->second));
    builtinByName[info->second] = id;
  }

  auto findSymbolByName = [&](const std::string &name) -> std::uint32_t {
    if (const auto found = rootByName.find(name); found != rootByName.end())
      return found->second;
    if (const auto found = builtinByName.find(name);
        found != builtinByName.end())
      return found->second;
    return 0;
  };

  // Build implementation records for both modules.
  for (std::uint32_t moduleId = 0; moduleId < 2; ++moduleId) {
    const auto &ast = package.modules[moduleId].ast;
    for (std::size_t itemIndex = 0; itemIndex < ast.items.size(); ++itemIndex) {
      const auto &item = ast.items[itemIndex];
      const auto *impl = std::get_if<ImplDecl>(&item.declaration);
      if (impl == nullptr)
        continue;
      ResolvedImpl resolved;
      resolved.moduleId = moduleId;
      resolved.itemIndex = itemIndex;
      resolved.trusted = impl->isTrust;
      if (const auto *named = std::get_if<NamedType>(&impl->type->node)) {
        if (!named->path.empty())
          resolved.targetSymbol = findSymbolByName(named->path.back().name);
      }
      if (impl->trait != nullptr) {
        if (const auto *named = std::get_if<NamedType>(&impl->trait->node)) {
          if (!named->path.empty()) {
            const auto symbol =
                findSymbolByName(named->path.back().name);
            if (symbol != 0)
              resolved.interfaceSymbol = symbol;
          }
        }
      }
      for (const auto &member : impl->members) {
        if (std::holds_alternative<DestroyDecl>(member.declaration))
          resolved.hasDestroy = true;
      }
      package.impls.push_back(std::move(resolved));
    }
  }

  package.moduleScopes.resize(2);
  // Prelude: all builtin top-level symbols are visible to the root module.
  for (const auto &[name, id] : builtinByName) {
    ModuleScopeBinding binding;
    binding.localName = name;
    binding.symbolId = id;
    binding.viaPrelude = true;
    package.moduleScopes[0].push_back(std::move(binding));
  }
  // Process explicit use declarations in the root module.
  for (const auto &use : package.modules[0].ast.uses) {
    if (use.hasGroup) {
      for (const auto &identifier : use.group) {
        const auto found = builtinByName.find(identifier.name);
        if (found == builtinByName.end())
          continue;
        ModuleScopeBinding binding;
        binding.localName = identifier.name;
        binding.symbolId = found->second;
        package.moduleScopes[0].push_back(std::move(binding));
      }
      continue;
    }
    if (use.path.empty())
      continue;
    const std::string &last = use.path.back().name;
    if (!last.empty() &&
        std::isupper(static_cast<unsigned char>(last[0]))) {
      const auto found = builtinByName.find(last);
      if (found != builtinByName.end()) {
        ModuleScopeBinding binding;
        binding.localName = last;
        binding.symbolId = found->second;
        package.moduleScopes[0].push_back(std::move(binding));
      }
      continue;
    }
    std::string qualified;
    for (const auto &segment : use.path)
      qualified += (qualified.empty() ? "" : ".") + segment.name;
    const auto moduleId = addSymbol(ResolvedSymbolKind::Module, 1, 0, last,
                                    qualified, Visibility::Public,
                                    spanOfAst(use.span));
    ModuleScopeBinding binding;
    binding.localName = last;
    binding.symbolId = moduleId;
    package.moduleScopes[0].push_back(std::move(binding));
  }
  for (const auto &item : package.modules[0].ast.items) {
    if (std::holds_alternative<ExampleDecl>(item.declaration)) {
      package.exampleModules.push_back(0);
      break;
    }
  }
  if (const auto found = rootByName.find("main");
      found != rootByName.end())
    package.entryFunctionSymbol = found->second;
  package.rootManifest.hasPackageSection = true;
  package.rootManifest.package.name = "app";
  package.rootManifest.package.hasName = true;
  return build;
}

PackageBuild buildMultiModulePackage(
    const std::vector<std::pair<std::string, std::string>> &moduleSources) {
  PackageBuild build;
  ParseResult builtinParsed = parseSource("<builtin>", kBuiltinStub);
  if (!builtinParsed.accepted()) {
    build.syntaxAccepted = false;
    build.error = "builtin stub syntax diagnostics";
    return build;
  }
  std::vector<ParseResult> parsedModules;
  parsedModules.reserve(moduleSources.size());
  for (const auto &[modulePath, source] : moduleSources) {
    ParseResult parsed = parseSource(modulePath + ".zn", source);
    if (!parsed.accepted()) {
      build.syntaxAccepted = false;
      build.error = "source syntax diagnostics in " + modulePath;
      return build;
    }
    parsedModules.push_back(std::move(parsed));
  }
  auto &package = build.package;
  package.rootPackage = "app";
  const std::uint32_t builtinId =
      static_cast<std::uint32_t>(moduleSources.size());
  for (std::size_t index = 0; index < moduleSources.size(); ++index) {
    LoadedModule module;
    module.id = static_cast<std::uint32_t>(index);
    const std::string &modulePath = moduleSources[index].first;
    const auto dot = modulePath.find('.');
    module.packageName =
        dot == std::string::npos ? modulePath : modulePath.substr(0, dot);
    module.modulePath = modulePath;
    module.filePath = modulePath + ".zn";
    module.displayPath = modulePath + ".zn";
    module.ast = std::move(parsedModules[index].file);
    package.modules.push_back(std::move(module));
  }
  LoadedModule builtinModule;
  builtinModule.id = builtinId;
  builtinModule.packageName = "builtin";
  builtinModule.modulePath = "builtin";
  builtinModule.filePath = "<builtin>";
  builtinModule.displayPath = "<builtin>";
  builtinModule.builtin = true;
  builtinModule.ast = std::move(builtinParsed.file);
  package.modules.push_back(std::move(builtinModule));

  auto addSymbol = [&](ResolvedSymbolKind kind, std::uint32_t moduleId,
                       std::size_t itemIndex, const std::string &name,
                       const std::string &qualified, Visibility visibility,
                       TextSpan span,
                       HirBuiltinTypeRole role = HirBuiltinTypeRole::None) {
    ResolvedSymbol symbol;
    symbol.id = static_cast<std::uint32_t>(package.symbols.size());
    symbol.kind = kind;
    symbol.moduleId = moduleId;
    symbol.itemIndex = itemIndex;
    symbol.packageName = moduleId == builtinId
                             ? "builtin"
                             : package.modules[moduleId].packageName;
    symbol.qualifiedName = qualified;
    symbol.name = name;
    symbol.visibility = visibility;
    symbol.builtinRole = role;
    symbol.span = span;
    package.symbols.push_back(std::move(symbol));
    return package.symbols.back().id;
  };
  auto spanOfAst = [](const frontend::SourceSpan &span) {
    TextSpan result;
    result.file = span.file;
    result.begin = {span.begin.offset, span.begin.line, span.begin.column};
    result.end = {span.end.offset, span.end.line, span.end.column};
    return result;
  };

  const std::size_t moduleCount = moduleSources.size() + 1;
  std::vector<std::unordered_map<std::string, std::uint32_t>> byModule(
      moduleCount);
  std::unordered_map<std::string, std::uint32_t> builtinByName;
  for (std::uint32_t moduleId = 0; moduleId < moduleCount; ++moduleId) {
    const auto &module = package.modules[moduleId];
    const bool builtin = moduleId == builtinId;
    for (std::size_t itemIndex = 0; itemIndex < module.ast.items.size();
         ++itemIndex) {
      const auto &item = module.ast.items[itemIndex];
      const auto info = itemSymbolInfo(item);
      if (!info)
        continue;
      const std::string qualified =
          builtin ? "builtin." + info->second
                  : module.modulePath + "." + info->second;
      const auto id = addSymbol(
          info->first, moduleId, itemIndex, info->second, qualified,
          builtin ? Visibility::Public : itemVisibility(item),
          spanOfAst(item.span),
          builtin ? builtinRoleForName(info->second)
                  : HirBuiltinTypeRole::None);
      byModule[moduleId][info->second] = id;
      if (builtin)
        builtinByName[info->second] = id;
    }
  }
  auto findSymbolByName = [&](std::uint32_t moduleId,
                              const std::string &name) -> std::uint32_t {
    if (const auto found = byModule[moduleId].find(name);
        found != byModule[moduleId].end())
      return found->second;
    if (const auto found = builtinByName.find(name);
        found != builtinByName.end())
      return found->second;
    return 0;
  };

  for (std::uint32_t moduleId = 0; moduleId < moduleCount; ++moduleId) {
    const auto &ast = package.modules[moduleId].ast;
    for (std::size_t itemIndex = 0; itemIndex < ast.items.size(); ++itemIndex) {
      const auto &item = ast.items[itemIndex];
      const auto *impl = std::get_if<ImplDecl>(&item.declaration);
      if (impl == nullptr)
        continue;
      ResolvedImpl resolved;
      resolved.moduleId = moduleId;
      resolved.itemIndex = itemIndex;
      resolved.trusted = impl->isTrust;
      if (const auto *named = std::get_if<NamedType>(&impl->type->node)) {
        if (!named->path.empty())
          resolved.targetSymbol =
              findSymbolByName(moduleId, named->path.back().name);
      }
      if (impl->trait != nullptr) {
        if (const auto *named = std::get_if<NamedType>(&impl->trait->node)) {
          if (!named->path.empty()) {
            const auto symbol =
                findSymbolByName(moduleId, named->path.back().name);
            if (symbol != 0)
              resolved.interfaceSymbol = symbol;
          }
        }
      }
      for (const auto &member : impl->members) {
        if (std::holds_alternative<DestroyDecl>(member.declaration))
          resolved.hasDestroy = true;
      }
      package.impls.push_back(std::move(resolved));
    }
  }

  package.moduleScopes.resize(moduleCount);
  for (std::uint32_t moduleId = 0; moduleId < moduleSources.size();
       ++moduleId) {
    for (const auto &[name, id] : builtinByName) {
      ModuleScopeBinding binding;
      binding.localName = name;
      binding.symbolId = id;
      binding.viaPrelude = true;
      package.moduleScopes[moduleId].push_back(std::move(binding));
    }
  }
  for (std::uint32_t moduleId = 0; moduleId < moduleSources.size();
       ++moduleId) {
    for (const auto &use : package.modules[moduleId].ast.uses) {
      if (use.hasGroup) {
        for (const auto &identifier : use.group) {
          const auto found = builtinByName.find(identifier.name);
          if (found == builtinByName.end())
            continue;
          ModuleScopeBinding binding;
          binding.localName = identifier.name;
          binding.symbolId = found->second;
          package.moduleScopes[moduleId].push_back(std::move(binding));
        }
        continue;
      }
      if (use.path.empty())
        continue;
      const std::string &last = use.path.back().name;
      if (!last.empty() && std::isupper(static_cast<unsigned char>(last[0]))) {
        const auto found = builtinByName.find(last);
        if (found != builtinByName.end()) {
          ModuleScopeBinding binding;
          binding.localName = last;
          binding.symbolId = found->second;
          package.moduleScopes[moduleId].push_back(std::move(binding));
        }
        continue;
      }
      std::string qualified;
      for (const auto &segment : use.path)
        qualified += (qualified.empty() ? "" : ".") + segment.name;
      std::uint32_t targetModuleId = builtinId;
      for (const auto &module : package.modules) {
        if (module.id == builtinId)
          continue;
        if (module.modulePath == qualified) {
          targetModuleId = module.id;
          break;
        }
      }
      const auto moduleSymbol =
          addSymbol(ResolvedSymbolKind::Module, targetModuleId, 0, last,
                    qualified, Visibility::Public, spanOfAst(use.span));
      ModuleScopeBinding binding;
      binding.localName = last;
      binding.symbolId = moduleSymbol;
      package.moduleScopes[moduleId].push_back(std::move(binding));
    }
  }
  for (std::uint32_t moduleId = 0; moduleId < moduleSources.size();
       ++moduleId) {
    for (const auto &item : package.modules[moduleId].ast.items) {
      if (std::holds_alternative<ExampleDecl>(item.declaration)) {
        package.exampleModules.push_back(moduleId);
        break;
      }
    }
  }
  for (std::uint32_t moduleId = 0; moduleId < moduleSources.size();
       ++moduleId) {
    if (package.modules[moduleId].modulePath != "app.main")
      continue;
    if (const auto found = byModule[moduleId].find("main");
        found != byModule[moduleId].end())
      package.entryFunctionSymbol = found->second;
  }
  package.rootManifest.hasPackageSection = true;
  package.rootManifest.package.name = "app";
  package.rootManifest.package.hasName = true;
  return build;
}

struct ExpectedMarker {
  int line = 0;
  std::string code;
};

std::vector<ExpectedMarker> extractMarkers(const std::string &source) {
  std::vector<ExpectedMarker> markers;
  std::regex pattern("expected-error(?:\\[(E\\d{4})\\])?");
  std::istringstream stream(source);
  std::string line;
  int lineNumber = 0;
  while (std::getline(stream, line)) {
    ++lineNumber;
    for (std::sregex_iterator it(line.begin(), line.end(), pattern), end;
         it != end; ++it) {
      ExpectedMarker marker;
      marker.line = lineNumber;
      marker.code = (*it)[1].str();
      markers.push_back(std::move(marker));
    }
  }
  return markers;
}

std::string readFile(const std::filesystem::path &path) {
  std::ifstream input(path, std::ios::binary);
  std::ostringstream buffer;
  buffer << input.rdbuf();
  return buffer.str();
}

std::string diagnosticText(const Diagnostic &diagnostic) {
  std::ostringstream out;
  out << diagnostic.code << " at " << diagnostic.primarySpan.file << ":"
      << diagnostic.primarySpan.begin.line << ":"
      << diagnostic.primarySpan.begin.column << " " << diagnostic.message;
  return out.str();
}

} // namespace

int main(int argc, char **argv) {
  std::filesystem::path sourceRoot;
#ifdef ZENO_SOURCE_DIR
  sourceRoot = ZENO_SOURCE_DIR;
#else
  sourceRoot = std::filesystem::current_path();
#endif
  if (argc > 1)
    sourceRoot = argv[1];
  const auto specRoot = sourceRoot / "tests" / "spec";
  std::vector<std::filesystem::path> passFiles;
  std::vector<std::filesystem::path> failFiles;
  auto collect = [](const std::filesystem::path &directory,
                    std::vector<std::filesystem::path> &out) {
    if (!std::filesystem::is_directory(directory))
      return;
    for (const auto &entry :
         std::filesystem::directory_iterator(directory)) {
      if (entry.is_regular_file() && entry.path().extension() == ".zn")
        out.push_back(entry.path());
    }
    std::sort(out.begin(), out.end());
  };
  collect(specRoot / "compile-pass", passFiles);
  collect(specRoot / "compile-fail", failFiles);
  if (passFiles.empty() || failFiles.empty()) {
    std::cerr << "FAIL missing tests/spec/compile-pass or compile-fail under "
              << specRoot << '\n';
    return 1;
  }
  int failures = 0;
  int passed = 0;
  auto process = [&](const std::filesystem::path &path, bool expectPass) {
    const std::string source = readFile(path);
    PackageBuild build = buildPackage(path.string(), source);
    if (!build.syntaxAccepted) {
      std::cerr << "FAIL " << path << ": " << build.error << '\n';
      ++failures;
      return;
    }
    FrontendCompileOptions options;
    options.checkOnly = !expectPass;
    options.buildTestHarness = expectPass;
    const FrontendCompileResult result =
        lowerResolvedPackage(build.package, options);
    std::vector<Diagnostic> errors;
    for (const auto &diagnostic : result.diagnostics)
      if (diagnostic.severity == "error")
        errors.push_back(diagnostic);
    if (expectPass) {
      if (!errors.empty()) {
        std::cerr << "FAIL " << path << " produced " << errors.size()
                  << " error diagnostic(s):\n";
        for (const auto &diagnostic : errors)
          std::cerr << "  " << diagnosticText(diagnostic) << '\n';
        ++failures;
        return;
      }
      ++passed;
      return;
    }
    const auto markers = extractMarkers(source);
    if (markers.empty()) {
      std::cerr << "FAIL " << path << ": no expected-error markers\n";
      ++failures;
      return;
    }
    std::vector<bool> used(errors.size(), false);
    bool ok = !errors.empty();
    for (const auto &marker : markers) {
      bool matched = false;
      for (std::size_t i = 0; i < errors.size(); ++i) {
        if (used[i])
          continue;
        const auto &diagnostic = errors[i];
        if (!diagnostic.isStaged &&
            diagnostic.primarySpan.begin.line ==
                static_cast<std::uint32_t>(marker.line) &&
            (marker.code.empty() || diagnostic.code == marker.code)) {
          used[i] = true;
          matched = true;
          break;
        }
      }
      if (!matched) {
        ok = false;
        std::cerr << "FAIL " << path << " missing diagnostic for line "
                  << marker.line << " code "
                  << (marker.code.empty() ? "<any>" : marker.code) << "\n";
        for (const auto &diagnostic : errors)
          std::cerr << "  got " << diagnosticText(diagnostic) << '\n';
      }
    }
    if (!ok)
      ++failures;
    else
      ++passed;
  };

  for (const auto &path : passFiles)
    process(path, true);
  for (const auto &path : failFiles)
    process(path, false);

  int syntheticTests = 0;
  auto runSynthetic = [&](const std::string &name, const std::string &source,
                          const std::function<bool(const HirModule &,
                                                   const MirModule &)> &check) {
    ++syntheticTests;
    PackageBuild build =
        buildPackage("synthetic_" + name + ".zn", source);
    if (!build.syntaxAccepted) {
      std::cerr << "FAIL synthetic/" << name << ": " << build.error << '\n';
      ++failures;
      return;
    }
    FrontendCompileOptions options;
    options.checkOnly = true;
    const FrontendCompileResult result =
        lowerResolvedPackage(build.package, options);
    bool ok = true;
    for (const auto &diagnostic : result.diagnostics) {
      if (diagnostic.severity != "error")
        continue;
      ok = false;
      std::cerr << "FAIL synthetic/" << name << " produced diagnostic: "
                << diagnosticText(diagnostic) << '\n';
    }
    if (ok && result.modules.empty()) {
      ok = false;
      std::cerr << "FAIL synthetic/" << name << " produced no module\n";
    }
    if (ok && !check(result.modules[0].hir, result.modules[0].mir)) {
      ok = false;
      std::cerr << "FAIL synthetic/" << name << " invariant check failed\n";
    }
    if (ok)
      ++passed;
    else
      ++failures;
  };

  auto hasFunction = [](const HirModule &hir, std::string_view prefix) {
    for (const auto &fn : hir.functions)
      if (fn.name.rfind(prefix, 0) == 0)
        return true;
    return false;
  };

  runSynthetic("patternAndEnumAggregate", R"ZENO(
fun choose(o: Option<U8>, fallback: U8) -> U8 {
    if o is Some(value) {
        return value
    }
    return fallback
}

fun pack(x: U8) -> Option<U8> {
    return Some(x)
}
)ZENO",
               [&](const HirModule &hir, const MirModule &mir) {
                 bool hasPayloadHelper = false;
                 bool hasEnumAggregate = false;
                 for (const auto &fn : hir.functions)
                   if (fn.name.find("__zeno_payload_") != std::string::npos)
                     hasPayloadHelper = true;
                 for (const auto &fn : mir.functions)
                   for (const auto &block : fn.blocks)
                     for (const auto &statement : block.statements)
                       if (const auto *assign =
                               std::get_if<MirAssignStatement>(
                                   &statement.payload)) {
                         if (const auto *aggregate =
                                 std::get_if<MirAggregateRvalue>(
                                     &assign->value)) {
                           if (aggregate->kind ==
                               MirAggregateKind::EnumVariant)
                             hasEnumAggregate = true;
                         }
                       }
                 return hasPayloadHelper && hasEnumAggregate;
               });

  runSynthetic("tupleEqualityAndSliceLoop", R"ZENO(
fun same(a: (U8, U8), b: (U8, U8)) -> Bool {
    return a == b
}

fun total(xs: Slice<U8>) -> U8 {
    var sum: U8 = 0
    for item in xs {
        sum = sum +% item
    }
    return sum
}
)ZENO",
               [&](const HirModule &hir, const MirModule &mir) {
                 (void)mir;
                 if (hasFunction(hir, "__zeno_compare_") ||
                     hasFunction(hir, "__zeno_for_"))
                   return false;
                 bool hasTupleGet = false;
                 bool hasLenHelper = false;
                 bool hasIndex = false;
                 bool hasFor = false;
                 for (const auto &fn : hir.functions) {
                   if (fn.name.find("__zeno_tuple_get_") != std::string::npos)
                     hasTupleGet = true;
                   if (fn.name.find("__zeno_len_") != std::string::npos)
                     hasLenHelper = true;
                 }
                 for (const auto &expr : hir.expressions) {
                   if (std::holds_alternative<HirIndexExpression>(
                           expr.payload))
                     hasIndex = true;
                   if (const auto *control =
                           std::get_if<HirControlExpression>(&expr.payload);
                       control != nullptr &&
                       std::holds_alternative<HirForExpression>(
                           control->control))
                     hasFor = true;
                 }
                 return hasTupleGet && hasLenHelper && hasIndex && hasFor;
               });

  runSynthetic("moveParameterDropFlag", R"ZENO(
struct NonCopy {
    value: U8
}

struct Holder {
    item: NonCopy
}

fun wrap(move x: NonCopy) -> Holder {
    return Holder { item: move x }
}
)ZENO",
               [&](const HirModule &, const MirModule &) { return true; });

  runSynthetic("builtinBodyAndConstMaterialization", R"ZENO(
fun answer() -> U8 {
    return builtinAnswer
}

fun doubled(value: U8) -> U8 {
    return builtinDouble(value)
}

fun forward() -> LaterBox {
    return LaterBox { value: 1 }
}

struct LaterBox {
    value: U8
}

enum LaterKind {
    First
    Second
}

fun chooseKind() -> U8 {
    let kind: LaterKind = .First
    let boxed = forward()
    return boxed.value + answer()
}
)ZENO",
               [&](const HirModule &hir, const MirModule &mir) {
                 (void)mir;
                 bool inlinedBuiltin = false;
                 bool materializedConst = false;
                 for (const auto &fn : hir.functions) {
                   if (fn.name.find("builtinDouble") != std::string::npos &&
                       !fn.isExtern && fn.body.has_value())
                     inlinedBuiltin = true;
                 }
                 for (const auto &decl : hir.declarations) {
                   if (decl.name.find("builtinAnswer") != std::string::npos &&
                       std::holds_alternative<HirConstDeclaration>(
                           decl.payload))
                     materializedConst = true;
                 }
                 return inlinedBuiltin && materializedConst;
               });

  runSynthetic("tableLiteralAndIndex", R"ZENO(
copy enum Btn {
    A
    B
}

copy struct Style {
    n: U8
}

const base: Style = Style { n: 1 }

const palette: Table<Btn, Style> = Table {
    .A: base,
    .B: Style { ..base, n: 2 },
}

fun pick(table: Table<Btn, Style>, key: Btn) -> U8 {
    return table[key].n
}

fun readPalette() -> U8 {
    return palette[.A].n
}
)ZENO",
               [&](const HirModule &hir, const MirModule &mir) {
                 (void)mir;
                 bool hasKeyConversion = false;
                 bool hasArrayType = false;
                 for (const auto &fn : hir.functions)
                   if (fn.name.find("__zeno_enum_to_u64_") != std::string::npos)
                     hasKeyConversion = true;
                 for (const auto &type : hir.types)
                   if (const auto *array =
                           std::get_if<HirArrayType>(&type.payload);
                       array != nullptr && array->length == 2)
                     hasArrayType = true;
                 return hasKeyConversion && hasArrayType;
               });

  runSynthetic("closureInferenceAndCapture", R"ZENO(
fun apply(f: fun(I32) -> I32) -> I32 {
    return f(1)
}

fun closureDemo() -> I32 {
    let bias: I32 = 7
    return apply(|x| x + bias)
}
)ZENO",
               [&](const HirModule &hir, const MirModule &mir) {
                 (void)mir;
                 return hasFunction(hir, "__zeno_lambda_");
               });

  runSynthetic("dynInterfaceDispatch", R"ZENO(
pub interface Writer {
    fun write(mut self, value: U8) -> U8
}

pub struct Counter {
    count: U8
}

impl Writer for Counter {
    fun write(mut self, value: U8) -> U8 {
        self.count = self.count +% value
        return self.count
    }
}

fun relay(mut writer: dyn Writer, value: U8) -> U8 {
    return writer.write(value)
}

fun dynDemo() -> U8 {
    var counter = Counter { count: 0 }
    return relay(mut counter, 3)
}
)ZENO",
               [&](const HirModule &hir, const MirModule &mir) {
                 (void)mir;
                 bool sawDynDeclaration = false;
                 bool sawDynWrap = false;
                 for (const auto &decl : hir.declarations)
                   if (decl.name.rfind("dyn Writer", 0) == 0)
                     sawDynDeclaration = true;
                 for (const auto &fn : hir.functions)
                   if (fn.name.find("__zeno_dyn_wrap_") == 0)
                     sawDynWrap = true;
                 return sawDynDeclaration && sawDynWrap;
               });

  ++syntheticTests;
  {
    const std::string testName = "multiModuleCrossCallSymbols";
    PackageBuild build = buildMultiModulePackage({
        {"app.main", R"ZENO(
use app.a
use app.b

fun main() -> U8 {
    return a.fromA(1) +% b.fromB(2)
}
)ZENO"},
        {"app.a", R"ZENO(
fun privateHelper(value: U8) -> U8 {
    return value +% 1
}

pub fun fromA(value: U8) -> U8 {
    return privateHelper(value) +% builtinIdentity(value)
}
)ZENO"},
        {"app.b", R"ZENO(
fun privateHelper(value: U8) -> U8 {
    return value +% 2
}

pub fun fromB(value: U8) -> U8 {
    return privateHelper(value) +% builtinIdentity(value)
}
)ZENO"},
    });
    bool ok = true;
    if (!build.syntaxAccepted) {
      ok = false;
      std::cerr << "FAIL synthetic/" << testName << ": " << build.error
                << '\n';
    }
    if (ok) {
      FrontendCompileOptions options;
      options.checkOnly = true;
      const FrontendCompileResult result =
          lowerResolvedPackage(build.package, options);
      for (const auto &diagnostic : result.diagnostics) {
        if (diagnostic.severity != "error")
          continue;
        ok = false;
        std::cerr << "FAIL synthetic/" << testName
                  << " produced diagnostic: " << diagnosticText(diagnostic)
                  << '\n';
      }
      if (ok && result.modules.size() != 3) {
        ok = false;
        std::cerr << "FAIL synthetic/" << testName
                  << " expected 3 lowered modules\n";
      }
      if (ok) {
        const auto &mainHir = result.modules[0].hir;
        const auto &aHir = result.modules[1].hir;
        const auto &bHir = result.modules[2].hir;
        auto hasFunction = [](const HirModule &hir, const std::string &name,
                              bool isExtern, bool hasBody) {
          for (const auto &function : hir.functions) {
            if (function.name != name)
              continue;
            if (function.isExtern != isExtern)
              continue;
            if (function.body.has_value() != hasBody)
              continue;
            return true;
          }
          return false;
        };
        const bool callerDeclaresA =
            hasFunction(mainHir, "app.a.fromA", true, false);
        const bool callerDeclaresB =
            hasFunction(mainHir, "app.b.fromB", true, false);
        const bool definesA = hasFunction(aHir, "app.a.fromA", false, true);
        const bool definesB = hasFunction(bHir, "app.b.fromB", false, true);
        const bool privateA =
            hasFunction(aHir, "app.a.privateHelper", false, true);
        const bool privateB =
            hasFunction(bHir, "app.b.privateHelper", false, true);
        auto findBuiltinCopy = [](const HirModule &hir) {
          for (const auto &function : hir.functions)
            if (!function.isExtern && function.body.has_value() &&
                function.name.rfind("builtin.builtinIdentity$mono$", 0) == 0)
              return function.name;
          return std::string();
        };
        const std::string builtinCopyA = findBuiltinCopy(aHir);
        const std::string builtinCopyB = findBuiltinCopy(bHir);
        bool plainPrivateName = false;
        for (const auto &function : aHir.functions)
          if (function.name == "privateHelper")
            plainPrivateName = true;
        for (const auto &function : bHir.functions)
          if (function.name == "privateHelper")
            plainPrivateName = true;
        if (!callerDeclaresA || !callerDeclaresB || !definesA || !definesB ||
            !privateA || !privateB || plainPrivateName ||
            builtinCopyA.empty() || builtinCopyA != builtinCopyB) {
          ok = false;
          std::cerr << "FAIL synthetic/" << testName
                    << " symbol naming invariant failed"
                    << " callerA=" << callerDeclaresA
                    << " callerB=" << callerDeclaresB
                    << " defineA=" << definesA << " defineB=" << definesB
                    << " privateA=" << privateA << " privateB=" << privateB
                    << " plainPrivate=" << plainPrivateName
                    << " builtinCopyA=" << builtinCopyA
                    << " builtinCopyB=" << builtinCopyB << '\n';
        }
      }
    }
    if (ok)
      ++passed;
    else
      ++failures;
  }

  std::cout << "source_lowering_test: " << passed << " passed, " << failures
            << " failed, "
            << (passFiles.size() + failFiles.size() + syntheticTests)
            << " total\n";
  return failures == 0 ? 0 : 1;
}
