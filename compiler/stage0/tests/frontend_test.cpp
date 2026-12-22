#include "../src/lexer.h"
#include "../src/parser.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#ifndef ZENO_SOURCE_DIR
#define ZENO_SOURCE_DIR "."
#endif

namespace {

using namespace zeno::stage0::frontend;

class TestFailure : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

void expect(bool condition, std::string_view message) {
  if (!condition)
    throw TestFailure(std::string(message));
}

ParseResult parseAccepted(std::string_view source,
                          std::string_view file = "test.zn") {
  ParseResult result = parseSource(std::string(file), source);
  if (!result.accepted()) {
    std::ostringstream message;
    message << "unexpected syntax diagnostics in " << file << ":";
    for (const auto &diagnostic : result.diagnostics) {
      message << "\n  " << syntaxDiagnosticCodeName(diagnostic.code) << " "
              << diagnostic.span.begin.line << ":"
              << diagnostic.span.begin.column << " "
              << diagnostic.message;
    }
    throw TestFailure(message.str());
  }
  return result;
}

const FunctionDecl *findFunction(const SourceFile &file,
                                 std::string_view name) {
  for (const auto &item : file.items) {
    if (const auto *function = std::get_if<FunctionDecl>(&item.declaration)) {
      if (function->signature.name.name == name)
        return function;
    }
  }
  return nullptr;
}

const RecordDecl *findRecord(const SourceFile &file, std::string_view name) {
  for (const auto &item : file.items) {
    if (const auto *record = std::get_if<RecordDecl>(&item.declaration)) {
      if (record->name.name == name)
        return record;
    }
  }
  return nullptr;
}

const EnumDecl *findEnum(const SourceFile &file, std::string_view name) {
  for (const auto &item : file.items) {
    if (const auto *enumeration = std::get_if<EnumDecl>(&item.declaration)) {
      if (enumeration->name.name == name)
        return enumeration;
    }
  }
  return nullptr;
}

void testLexerTokens() {
  {
    LexResult lexed = lexSource("lex.zn", "let x = 0xFF 0b1010 1_000 42u8 1.5 2.5e-1 0..2");
    expect(lexed.diagnostics.empty(), "valid literals should lex cleanly");
    const auto &tokens = lexed.tokens;
    expect(tokens.size() >= 13, "expected literal tokens");
    expect(tokens[0].kind == TokenKind::KwLet, "first token should be let");
    expect(tokens[1].kind == TokenKind::Identifier, "second token should be x");
    expect(tokens[2].kind == TokenKind::Equal, "third token should be '='");
    expect(tokens[3].kind == TokenKind::IntegerLiteral &&
               std::get<std::uint64_t>(tokens[3].value) == 255,
           "hex literal should decode to 255");
    expect(tokens[4].kind == TokenKind::IntegerLiteral &&
               std::get<std::uint64_t>(tokens[4].value) == 10,
           "binary literal should decode to 10");
    expect(tokens[5].kind == TokenKind::IntegerLiteral &&
               std::get<std::uint64_t>(tokens[5].value) == 1000,
           "underscores should be ignored in decimal literal");
    expect(tokens[6].kind == TokenKind::IntegerLiteral &&
               std::get<std::uint64_t>(tokens[6].value) == 42 &&
               tokens[6].suffix == "u8",
           "numeric suffix should be preserved");
    expect(tokens[7].kind == TokenKind::FloatLiteral &&
               std::get<double>(tokens[7].value) == 1.5,
           "float literal");
    expect(tokens[8].kind == TokenKind::FloatLiteral &&
               std::get<double>(tokens[8].value) == 0.25,
           "exponent float literal");
    expect(tokens[9].kind == TokenKind::IntegerLiteral &&
               std::get<std::uint64_t>(tokens[9].value) == 0,
           "range should not turn into a float");
    expect(tokens[10].kind == TokenKind::DotDot, "range token");
    expect(tokens[11].kind == TokenKind::IntegerLiteral &&
               std::get<std::uint64_t>(tokens[11].value) == 2,
           "range end");
  }
  {
    LexResult lexed = lexSource("lex.zn", "'outer: 'a' '你' '\\n'");
    expect(lexed.diagnostics.empty(), "labels and chars should lex cleanly");
    expect(lexed.tokens.size() >= 6, "expected label and char tokens");
    expect(lexed.tokens[0].kind == TokenKind::Label &&
               lexed.tokens[0].text == "outer",
           "loop label");
    expect(lexed.tokens[1].kind == TokenKind::Colon, "label colon");
    expect(lexed.tokens[2].kind == TokenKind::CharLiteral &&
               std::get<char32_t>(lexed.tokens[2].value) == U'a',
           "ascii character literal");
    expect(lexed.tokens[3].kind == TokenKind::CharLiteral &&
               std::get<char32_t>(lexed.tokens[3].value) == 0x4F60,
           "unicode character literal");
    expect(lexed.tokens[4].kind == TokenKind::CharLiteral &&
               std::get<char32_t>(lexed.tokens[4].value) == U'\n',
           "escaped character literal");
  }
  {
    LexResult lexed =
        lexSource("lex.zn", "\"a\\n{b:debug} {{}}\" // tail\n/* block\n*/");
    expect(lexed.diagnostics.empty(), "string interpolation and comments");
    expect(lexed.tokens[0].kind == TokenKind::StringLiteral,
           "string token first");
    const auto *parts =
        std::get_if<std::vector<StringPartToken>>(&lexed.tokens[0].value);
    expect(parts != nullptr && parts->size() == 3,
           "expected three string parts");
    expect(!(*parts)[0].interpolation && (*parts)[0].text == "a\n",
           "decoded literal prefix");
    expect((*parts)[1].interpolation && (*parts)[1].text == "b" &&
               (*parts)[1].format == "debug",
           "interpolation expression and format spec");
    expect(!(*parts)[2].interpolation && (*parts)[2].text == " {}",
           "escaped braces");
    bool sawNewlineAfterComment = false;
    for (const auto &token : lexed.tokens) {
      if (token.kind == TokenKind::Newline && token.span.begin.line == 1)
        sawNewlineAfterComment = true;
    }
    expect(sawNewlineAfterComment, "comment newline should still terminate line");
  }
  {
    LexResult lexed = lexSource(
        "ops.zn",
        "= += -= *= /= %= +%= -%= *%= &= |= ^= <<= >>= .. ..= -> => ==> *% +% -%");
    expect(lexed.diagnostics.empty(), "operators should lex cleanly");
    const std::vector<TokenKind> expected = {
        TokenKind::Equal,              TokenKind::PlusEqual,
        TokenKind::MinusEqual,         TokenKind::StarEqual,
        TokenKind::SlashEqual,         TokenKind::PercentEqual,
        TokenKind::PlusPercentEqual,   TokenKind::MinusPercentEqual,
        TokenKind::StarPercentEqual,   TokenKind::AmpEqual,
        TokenKind::PipeEqual,          TokenKind::CaretEqual,
        TokenKind::ShiftLeftEqual,     TokenKind::ShiftRightEqual,
        TokenKind::DotDot,             TokenKind::DotDotEqual,
        TokenKind::Arrow,              TokenKind::FatArrow,
        TokenKind::Implication,        TokenKind::StarPercent,
        TokenKind::PlusPercent,        TokenKind::MinusPercent,
        TokenKind::EndOfFile,
    };
    expect(lexed.tokens.size() == expected.size(), "operator token count");
    for (std::size_t i = 0; i < expected.size(); ++i) {
      expect(lexed.tokens[i].kind == expected[i],
             "operator token kind mismatch");
    }
  }
  {
    LexResult lexed = lexSource("lex.zn", "\"你好\"");
    expect(lexed.diagnostics.empty(), "utf8 string");
    const auto &token = lexed.tokens[0];
    expect(token.kind == TokenKind::StringLiteral, "string token");
    expect(token.span.end.offset - token.span.begin.offset == 8,
           "span offsets are UTF-8 byte offsets");
    expect(token.span.begin.column == 1 && token.span.end.column == 9,
           "columns count UTF-8 bytes");
  }
  {
    LexResult lexed = lexSource("lex.zn", "\"unterminated\n$");
    expect(lexed.diagnostics.size() >= 2,
           "unterminated string and illegal symbol should diagnose");
    bool sawUnclosed = false;
    bool sawIllegal = false;
    for (const auto &diagnostic : lexed.diagnostics) {
      sawUnclosed |= diagnostic.code == SyntaxDiagnosticCode::Unclosed;
      sawIllegal |= diagnostic.code == SyntaxDiagnosticCode::IllegalSymbol;
    }
    expect(sawUnclosed, "unterminated string uses E0002");
    expect(sawIllegal, "illegal symbol uses E0001");
  }
  {
    LexResult lexed = lexSource("lex.zn", "/* unterminated");
    expect(lexed.diagnostics.size() == 1 &&
               lexed.diagnostics[0].code == SyntaxDiagnosticCode::Unclosed,
           "unterminated block comment should diagnose");
  }
}

void testAwaitPrefix() {
  ParseResult result = parseAccepted(R"(
fun f() {
    let a = await fetch(url)?
    let b = await conn?.read(move buf)?
}
)");
  const FunctionDecl *function = findFunction(result.file, "f");
  expect(function != nullptr && function->body != nullptr, "function f");
  expect(function->body->statements.size() == 2, "two bindings");
  const auto *first =
      std::get_if<BindingStatement>(&function->body->statements[0]->node);
  expect(first != nullptr && first->initializer != nullptr, "first binding");
  const auto *firstTry = std::get_if<TryExpr>(&first->initializer->node);
  expect(firstTry != nullptr, "await fetch(url)? binds ? outside await");
  const auto *firstAwait =
      std::get_if<AwaitExpr>(&firstTry->operand->node);
  expect(firstAwait != nullptr, "await expression inside try");
  const auto *fetchCall = std::get_if<CallExpr>(&firstAwait->operand->node);
  expect(fetchCall != nullptr, "await operand is a call");
  const auto *fetchName = std::get_if<NameExpr>(&fetchCall->callee->node);
  expect(fetchName != nullptr && fetchName->name.name == "fetch",
         "fetch callee");

  const auto *second =
      std::get_if<BindingStatement>(&function->body->statements[1]->node);
  expect(second != nullptr && second->initializer != nullptr,
         "second binding");
  const auto *secondTry = std::get_if<TryExpr>(&second->initializer->node);
  expect(secondTry != nullptr, "trailing ? binds outside await");
  const auto *secondAwait =
      std::get_if<AwaitExpr>(&secondTry->operand->node);
  expect(secondAwait != nullptr, "await wraps target");
  const auto *readCall =
      std::get_if<CallExpr>(&secondAwait->operand->node);
  expect(readCall != nullptr && readCall->arguments.size() == 1,
         "read call with one argument");
  const auto *readField =
      std::get_if<FieldExpr>(&readCall->callee->node);
  expect(readField != nullptr && readField->name.name == "read",
         "read member access");
  const auto *connTry = std::get_if<TryExpr>(&readField->object->node);
  expect(connTry != nullptr,
         "first ? in conn?.read applies to conn before await");
  const auto *connName = std::get_if<NameExpr>(&connTry->operand->node);
  expect(connName != nullptr && connName->name.name == "conn",
         "conn operand");
  const auto *moveArg =
      std::get_if<AccessExpr>(&readCall->arguments[0]->node);
  expect(moveArg != nullptr && moveArg->access == AccessMode::Move,
         "move buffer argument");
}

void testReturnTypeFromAndViews() {
  ParseResult result = parseAccepted(R"(
fun g(a: Text) -> mut Text from self, a.b {}

pub copy view struct Slice<T> {
    pub len: USize
}

pub mut view struct MutSlice<T> {}

pub view struct Cursor {
    input: Text
}

@Derive(Eq, Debug)
pub copy enum State {
    Normal
    Hovered
}

@Pure @NoAlloc
const fun keep(value: I32) -> I32 from value {
    return value
}
)");
  const FunctionDecl *g = findFunction(result.file, "g");
  expect(g != nullptr, "function g");
  expect(g->signature.returnType.isMutable, "mut return position");
  expect(g->signature.returnType.type != nullptr, "return type present");
  const auto *returnNamed =
      std::get_if<NamedType>(&g->signature.returnType.type->node);
  expect(returnNamed != nullptr && returnNamed->path.size() == 1 &&
             returnNamed->path[0].name == "Text",
         "return type named Text");
  expect(g->signature.returnType.from.size() == 2,
         "from list has two source paths");
  expect(g->signature.returnType.from[0].segments.size() == 1 &&
             g->signature.returnType.from[0].segments[0].name == "self",
         "from self");
  expect(g->signature.returnType.from[1].segments.size() == 2 &&
             g->signature.returnType.from[1].segments[0].name == "a" &&
             g->signature.returnType.from[1].segments[1].name == "b",
         "from a.b");

  const RecordDecl *slice = findRecord(result.file, "Slice");
  expect(slice != nullptr && slice->view == ViewKind::Shared &&
             slice->isCopy && slice->generics.size() == 1 &&
             slice->fields.size() == 1 &&
             slice->fields[0].visibility == Visibility::Public,
         "copy view struct Slice<T>");
  const RecordDecl *mutSlice = findRecord(result.file, "MutSlice");
  expect(mutSlice != nullptr && mutSlice->view == ViewKind::Mutable &&
             !mutSlice->isCopy,
         "mut view struct MutSlice<T>");
  const RecordDecl *cursor = findRecord(result.file, "Cursor");
  expect(cursor != nullptr && cursor->view == ViewKind::Shared &&
             !cursor->isCopy,
         "view struct Cursor");
  const EnumDecl *state = findEnum(result.file, "State");
  expect(state != nullptr && state->isCopy && state->variants.size() == 2,
         "copy enum State");
  const FunctionDecl *keep = findFunction(result.file, "keep");
  expect(keep != nullptr && keep->isConst,
         "const fun declaration");
  const auto &keepItem = result.file.items.back();
  expect(keepItem.annotations.size() == 2, "two annotations on const fun");
}

void testExampleHoleAndExpect() {
  ParseResult result = parseAccepted(R"(
fun header(data: Bytes) -> U16 {
    if data.len() < 2 {
        return 0
    }
    return hole(word)
}

fun todo() -> I32 {
    return hole
}

example header {
    expect header([1, 2].view()) == 513
    let value = 1
    expect value == 1
}
)");
  const FunctionDecl *header = findFunction(result.file, "header");
  expect(header != nullptr && header->body != nullptr,
         "header function");
  expect(header->body->statements.size() == 2, "header statements");
  const auto *ifStatement = std::get_if<ExpressionStatement>(
      &header->body->statements[0]->node);
  expect(ifStatement != nullptr &&
             std::holds_alternative<IfExpr>(ifStatement->expression->node),
         "if expression statement");
  const auto *returnHole = std::get_if<ReturnStatement>(
      &header->body->statements[1]->node);
  expect(returnHole != nullptr && returnHole->value != nullptr,
         "return hole statement");
  const auto *namedHole = std::get_if<HoleExpr>(&returnHole->value->node);
  expect(namedHole != nullptr && namedHole->name.has_value() &&
             namedHole->name->name == "word",
         "hole(word)");

  const FunctionDecl *todo = findFunction(result.file, "todo");
  expect(todo != nullptr && todo->body != nullptr &&
             todo->body->statements.size() == 1,
         "todo function");
  const auto *todoReturn =
      std::get_if<ReturnStatement>(&todo->body->statements[0]->node);
  expect(todoReturn != nullptr && todoReturn->value != nullptr,
         "todo return");
  const auto *anonymousHole =
      std::get_if<HoleExpr>(&todoReturn->value->node);
  expect(anonymousHole != nullptr && !anonymousHole->name.has_value(),
         "anonymous hole");

  const ExampleDecl *example = nullptr;
  for (const auto &item : result.file.items) {
    if (const auto *candidate = std::get_if<ExampleDecl>(&item.declaration))
      example = candidate;
  }
  expect(example != nullptr && example->name.name == "header" &&
             example->body != nullptr && example->body->statements.size() == 3,
         "example declaration");
  expect(std::holds_alternative<ExpectStatement>(
             example->body->statements[0]->node),
         "first example statement is expect");
  expect(std::holds_alternative<ExpectStatement>(
             example->body->statements[2]->node),
         "last example statement is expect");
}

void testAnnotationsAndIsImplication() {
  ParseResult result = parseAccepted(R"(
@Ensures(result is Some(slot) ==> self.hasSlot(slot))
@Requires(index < self.len())
pub fun at(self, index: USize) -> U8 from self
)");
  const auto &item = result.file.items.back();
  expect(item.annotations.size() == 2, "two contract annotations");
  const Annotation &ensures = item.annotations[0];
  expect(ensures.name.name == "Ensures" && ensures.arguments.size() == 1,
         "Ensures annotation");
  const auto *implication =
      std::get_if<BinaryExpr>(&ensures.arguments[0]->node);
  expect(implication != nullptr &&
             implication->op == BinaryOperator::Implication,
         "implication in Ensures");
  const auto *isExpr = std::get_if<IsExpr>(&implication->left->node);
  expect(isExpr != nullptr, "is pattern on left of implication");
  const auto *pattern = std::get_if<PathPattern>(&isExpr->pattern->node);
  expect(pattern != nullptr && pattern->path.size() == 1 &&
             pattern->path[0].name == "Some" &&
             pattern->payloadKind == PatternPayloadKind::Positional &&
             pattern->positional.size() == 1 &&
             std::holds_alternative<BindingPattern>(
                 pattern->positional[0]->node),
         "Some(slot) pattern");
}

void testStructLiteralBaseAndClosures() {
  ParseResult result = parseAccepted(R"(
const baseStyle: ButtonStyle = ButtonStyle { background: 0x10, radius: 8 }
pub const brand: Theme = Theme {
    ..lightTheme,
    button: Table {
        ..lightTheme.button,
        .Normal: ButtonStyle { ..lightTheme.button[.Normal], background: 0x20 },
    },
}

fun thread(f: I32) -> I32 {
    let handle = spawn(|| [move work] { process(move work) })
    for mut sample in mut samples {
        sample -%= 1
    }
    match f {
        0 => return 1
        _ => return 2
    }
}
)");
  const Item &brandItem = result.file.items[1];
  const auto *brand = std::get_if<ConstantDecl>(&brandItem.declaration);
  expect(brand != nullptr && brand->value != nullptr, "brand constant");
  const auto *themeLiteral =
      std::get_if<StructLiteralExpr>(&brand->value->node);
  expect(themeLiteral != nullptr && themeLiteral->base.has_value() &&
             themeLiteral->entries.size() == 1,
         "Theme struct literal with base");
  const auto *baseName =
      std::get_if<NameExpr>(&themeLiteral->base->expression->node);
  expect(baseName != nullptr && baseName->name.name == "lightTheme",
         "base expression");
  const auto &buttonEntry = themeLiteral->entries[0];
  expect(!buttonEntry.key.relative && buttonEntry.key.name.name == "button",
         "button entry");
  const auto *tableLiteral =
      std::get_if<StructLiteralExpr>(&buttonEntry.value->node);
  expect(tableLiteral != nullptr && tableLiteral->base.has_value() &&
             tableLiteral->entries.size() == 1,
         "nested Table literal");
  const auto &normalEntry = tableLiteral->entries[0];
  expect(normalEntry.key.relative && normalEntry.key.name.name == "Normal",
         "enum shorthand table key");
  const auto *normalLiteral =
      std::get_if<StructLiteralExpr>(&normalEntry.value->node);
  expect(normalLiteral != nullptr && normalLiteral->base.has_value(),
         "ButtonStyle literal with indexed base");
  const auto *baseIndex =
      std::get_if<IndexExpr>(&normalLiteral->base->expression->node);
  expect(baseIndex != nullptr, "base with index");
  const auto *indexShort =
      std::get_if<EnumShortExpr>(&baseIndex->index->node);
  expect(indexShort != nullptr && indexShort->name.name == "Normal",
         "enum shorthand index");

  const FunctionDecl *thread = findFunction(result.file, "thread");
  expect(thread != nullptr && thread->body != nullptr &&
             thread->body->statements.size() == 3,
         "thread statements");
  const auto *binding = std::get_if<BindingStatement>(
      &thread->body->statements[0]->node);
  expect(binding != nullptr && binding->initializer != nullptr,
         "handle binding");
  const auto *spawnCall =
      std::get_if<CallExpr>(&binding->initializer->node);
  expect(spawnCall != nullptr && spawnCall->arguments.size() == 1,
         "spawn call");
  const auto *closure =
      std::get_if<ClosureExpr>(&spawnCall->arguments[0]->node);
  expect(closure != nullptr && closure->parameters.empty() &&
             closure->hasCaptureList && closure->captures.size() == 1 &&
             closure->captures[0].moveCapture &&
             closure->captures[0].name.name == "work",
         "closure capture list");
  expect(closure != nullptr && closure->body != nullptr &&
             std::holds_alternative<BlockExpr>(closure->body->node),
         "closure block body");

  const auto *forStatement =
      std::get_if<ForStatement>(&thread->body->statements[1]->node);
  expect(forStatement != nullptr && forStatement->access.has_value() &&
             *forStatement->access == AccessMode::Mut,
         "for mut statement");
  const auto *iterable =
      std::get_if<AccessExpr>(&forStatement->iterable->node);
  expect(iterable != nullptr && iterable->access == AccessMode::Mut,
         "for iterable access");
  expect(forStatement->body->statements.size() == 1 &&
             std::holds_alternative<AssignmentStatement>(
                 forStatement->body->statements[0]->node),
         "for body assignment");

  const auto *matchExpression =
      std::get_if<ExpressionStatement>(&thread->body->statements[2]->node);
  expect(matchExpression != nullptr, "match statement");
  const auto *match =
      std::get_if<MatchExpr>(&matchExpression->expression->node);
  expect(match != nullptr && match->arms.size() == 2, "match arms");
  expect(match->arms[0].statementBody != nullptr &&
             std::holds_alternative<ReturnStatement>(
                 match->arms[0].statementBody->node),
         "return arm body");
  expect(match->arms[1].statementBody != nullptr,
         "second return arm body");
}

void testInterpolationExpressionAndCharCalls() {
  ParseResult interpolationResult = parseAccepted(R"(
fun show(value: I32) -> Text {
    return "x={value:debug}"
}
)");
  const FunctionDecl *show = findFunction(interpolationResult.file, "show");
  expect(show != nullptr && show->body != nullptr &&
             show->body->statements.size() == 1,
         "show function");
  const auto *showReturn =
      std::get_if<ReturnStatement>(&show->body->statements[0]->node);
  expect(showReturn != nullptr, "show return");
  const auto *string =
      std::get_if<StringLiteralExpr>(&showReturn->value->node);
  expect(string != nullptr && string->hasInterpolation &&
             string->parts.size() == 2,
         "string literal parts");
  expect(!string->parts[0].interpolation && string->parts[0].text == "x=",
         "literal part");
  expect(string->parts[1].interpolation &&
             string->parts[1].format == "debug" &&
             string->parts[1].expression != nullptr &&
             std::holds_alternative<NameExpr>(
                 string->parts[1].expression->node),
         "interpolated expression part");

  ParseResult charResult = parseAccepted(R"(
example chars {
    expect 'A'.isAsciiAlphabetic()
    expect '😀'.lenUtf8() == 4
    expect '\n'.isAsciiWhitespace()
}
)");
  expect(charResult.file.items.size() == 1, "char example");
  const auto *example =
      std::get_if<ExampleDecl>(&charResult.file.items[0].declaration);
  expect(example != nullptr && example->body->statements.size() == 3,
         "char example statements");
  expect(std::holds_alternative<ExpectStatement>(
             example->body->statements[1]->node),
         "char expect statement");
}

void testAdditionalGrammarProductions() {
  ParseResult result = parseAccepted(R"(
use std.io.{IoError, Stdin}

trust extern "zeno_puts" fun puts(text: Text) -> I32

static counter: I32 = 0

type Pair = (I32, I32)

annotation Hot { @Pure @NoAlloc }

@Hot
pub fun compute<const N: USize>(value: dyn Writer, f: fun(x: I32) -> I32) -> I32 {
    'outer: for i in 0..N {
        if i == 2 {
            break 'outer
        }
        continue 'outer
    }
    let result = loop {
        break 1
    }
    let select = match value {
        0 => 10,
        1 | 2 => 20,
        3..=9 if true => 30,
        _ => 40,
    }
    let trusted = trust {
        f(result + select)
    }
    let boxed = Box<I32> { value: call::<I32>(1, 2) }
    return trusted
}
)");
  expect(result.file.items.size() == 5, "expected five top-level items");
  const FunctionDecl *compute = findFunction(result.file, "compute");
  expect(compute != nullptr && compute->body != nullptr,
         "compute function parsed");
  expect(compute->signature.parameters.size() == 2,
         "dyn and function type parameters");
  const TypeNode *firstParam = compute->signature.parameters[0].type.get();
  expect(firstParam != nullptr &&
             std::holds_alternative<DynType>(firstParam->node),
         "dyn parameter type");
  const TypeNode *secondParam = compute->signature.parameters[1].type.get();
  expect(secondParam != nullptr &&
             std::holds_alternative<FunctionType>(secondParam->node),
         "function type parameter");
  const auto *functionType =
      std::get_if<FunctionType>(&secondParam->node);
  expect(functionType != nullptr &&
             functionType->parameters.size() == 1 &&
             functionType->parameters[0].name.has_value() &&
             functionType->returnType.has_value(),
         "named function type parameter with return type");

  ParseResult trailing = parseAccepted(R"(
use std.env.{args, var}

interface Marker: A, B, {}

fun trailing(x: Text) -> Text from x, {
    let value = env.var("ZENO")
    return x
}
)");
  expect(trailing.file.uses.size() == 1 &&
             trailing.file.uses[0].group.size() == 2,
         "use group may import contextual stdlib names");
  expect(trailing.file.uses[0].group[1].name == "var",
         "var name in use group");
  const auto *marker = std::get_if<InterfaceDecl>(
      &trailing.file.items[0].declaration);
  expect(marker != nullptr && marker->supertraits.size() == 2,
         "trailing comma in interface supertraits");
  const FunctionDecl *trailingFn = findFunction(trailing.file, "trailing");
  expect(trailingFn != nullptr &&
             trailingFn->signature.returnType.from.size() == 1,
         "trailing comma in from list");
}

void testDocComments() {
  {
    LexResult lexed = lexSource(
        "doc.zn",
        "//! 模块说明\n//!   indented\n/// 第一行\n///\n///noSpace\n//// banner\n// plain\n");
    expect(lexed.diagnostics.empty(), "doc comments should lex cleanly");
    std::vector<const Token *> docs;
    for (const auto &token : lexed.tokens) {
      if (token.kind == TokenKind::ModuleDocComment ||
          token.kind == TokenKind::DocComment) {
        docs.push_back(&token);
      }
    }
    expect(docs.size() == 5,
           "expected two module doc comments and three item doc comments");
    expect(docs[0]->kind == TokenKind::ModuleDocComment &&
               docs[0]->text == "模块说明" && docs[0]->raw == "//! 模块说明",
           "module doc strips prefix and one space");
    expect(docs[1]->kind == TokenKind::ModuleDocComment &&
               docs[1]->text == "  indented",
           "module doc preserves indentation after first space");
    expect(docs[2]->kind == TokenKind::DocComment &&
               docs[2]->text == "第一行",
           "outer doc comment text");
    expect(docs[3]->kind == TokenKind::DocComment && docs[3]->text.empty(),
           "empty doc comment line");
    expect(docs[4]->kind == TokenKind::DocComment &&
               docs[4]->text == "noSpace",
           "doc comment without space after ///");
  }
  {
    ParseResult result = parseAccepted(R"(//! 模块总览
//!
//! 补充说明。

use std.io

//// 分隔线不是文档注释

/// 结构体文档
pub struct Boxed {
    /// 字段文档
    pub value: I32
}

/// 枚举文档
pub copy enum Mode {
    /// 变体文档
    Fast
    /// 带字段变体
    Custom {
        /// 变体字段文档
        limit: USize
    }
}

/// 接口文档
pub interface Worker {
    /// 关联类型文档
    type Output

    /// 方法文档
    @May(IO)
    fun run(self) -> Self.Output
}

/// 实现文档
impl Boxed {
    /// 实现方法文档
    @Pure
    pub fun get(self) -> I32 {
        return self.value
    }
}

/// 函数文档
@Pure @NoAlloc
pub fun answer() -> I32 {
    return 42
}
)");
    expect(result.file.docs.size() == 3, "three module doc lines");
    expect(result.file.docs[0].text == "模块总览" &&
               result.file.docs[1].text.empty() &&
               result.file.docs[2].text == "补充说明。",
           "module doc contents");
    expect(result.file.items.size() == 5, "five documented items");

    const auto &recordItem = result.file.items[0];
    expect(recordItem.docs.size() == 1 && recordItem.docs[0].text == "结构体文档",
           "record item doc");
    const auto *record = std::get_if<RecordDecl>(&recordItem.declaration);
    expect(record != nullptr && record->fields.size() == 1 &&
               record->fields[0].docs.size() == 1 &&
               record->fields[0].docs[0].text == "字段文档",
           "struct field doc");

    const auto &enumItem = result.file.items[1];
    expect(enumItem.docs.size() == 1 && enumItem.docs[0].text == "枚举文档",
           "enum item doc");
    const auto *enumeration = std::get_if<EnumDecl>(&enumItem.declaration);
    expect(enumeration != nullptr && enumeration->variants.size() == 2 &&
               enumeration->variants[0].docs.size() == 1 &&
               enumeration->variants[0].docs[0].text == "变体文档" &&
               enumeration->variants[1].docs.size() == 1 &&
               enumeration->variants[1].fields.size() == 1 &&
               enumeration->variants[1].fields[0].docs.size() == 1 &&
               enumeration->variants[1].fields[0].docs[0].text == "变体字段文档",
           "enum variant and variant field docs");

    const auto &interfaceItem = result.file.items[2];
    const auto *iface = std::get_if<InterfaceDecl>(&interfaceItem.declaration);
    expect(iface != nullptr && iface->members.size() == 2 &&
               iface->members[0].docs.size() == 1 &&
               iface->members[0].docs[0].text == "关联类型文档" &&
               iface->members[1].docs.size() == 1 &&
               iface->members[1].docs[0].text == "方法文档" &&
               iface->members[1].annotations.size() == 1,
           "interface member docs");

    const auto &implItem = result.file.items[3];
    const auto *implDecl = std::get_if<ImplDecl>(&implItem.declaration);
    expect(implDecl != nullptr && implDecl->members.size() == 1 &&
               implDecl->members[0].docs.size() == 1 &&
               implDecl->members[0].docs[0].text == "实现方法文档" &&
               implDecl->members[0].annotations.size() == 1,
           "impl member docs");

    const auto &fnItem = result.file.items[4];
    expect(fnItem.docs.size() == 1 && fnItem.docs[0].text == "函数文档" &&
               fnItem.annotations.size() == 2,
           "annotated function doc");
  }
  {
    ParseResult result = parseSource("bad_docs.zn", R"(/// doc on use
use std.io
//! late module doc

@Pure
/// doc after annotation
fun f() -> I32 {
    /// doc inside block
    return 1
}

struct BadStruct {
    x: I32
    /// dangling field doc
}

/// dangling eof doc
)");
    expect(!result.accepted(), "misplaced doc comments must diagnose");
    expect(result.file.uses.size() == 1, "recovery keeps use declaration");
    expect(findFunction(result.file, "f") != nullptr,
           "recovery keeps function after misplaced docs");
    expect(findRecord(result.file, "BadStruct") != nullptr,
           "recovery keeps struct with dangling field doc");
    bool sawUseErr = false;
    bool sawModuleErr = false;
    bool sawOrderErr = false;
    bool sawBlockErr = false;
    bool sawFieldErr = false;
    bool sawEofErr = false;
    for (const auto &diag : result.diagnostics) {
      if (diag.code == SyntaxDiagnosticCode::SyntaxNotAllowed &&
          diag.message.find("cannot attach to 'use'") != std::string::npos)
        sawUseErr = true;
      if (diag.code == SyntaxDiagnosticCode::SyntaxNotAllowed &&
          diag.message.find("only allowed at the top of a file") !=
              std::string::npos)
        sawModuleErr = true;
      if (diag.code == SyntaxDiagnosticCode::SyntaxNotAllowed &&
          diag.message.find("must precede annotations") != std::string::npos)
        sawOrderErr = true;
      if (diag.code == SyntaxDiagnosticCode::SyntaxNotAllowed &&
          diag.message.find("not allowed inside a block") != std::string::npos)
        sawBlockErr = true;
      if (diag.code == SyntaxDiagnosticCode::MissingSymbol &&
          diag.message.find("expected field after doc comments") !=
              std::string::npos)
        sawFieldErr = true;
      if (diag.code == SyntaxDiagnosticCode::MissingSymbol &&
          diag.message.find("expected declaration after doc comments") !=
              std::string::npos)
        sawEofErr = true;
    }
    expect(sawUseErr, "diagnose /// before use");
    expect(sawModuleErr, "diagnose //! after use");
    expect(sawOrderErr, "diagnose /// after annotation");
    expect(sawBlockErr, "diagnose /// inside block");
    expect(sawFieldErr, "diagnose dangling /// in struct");
    expect(sawEofErr, "diagnose dangling /// at eof");
  }
}

void testErrorRecovery() {
  {
    ParseResult result = parseSource("recover.zn", R"(
struct Broken {
    x:
}
fun good() -> I32 {
    return 1
}
)");
    expect(!result.accepted(), "broken field type should diagnose");
    expect(result.file.items.size() == 2,
           "recovery must preserve the following declaration");
    expect(findFunction(result.file, "good") != nullptr,
           "following function should still be parsed");
    expect(findRecord(result.file, "Broken") != nullptr,
           "incomplete record should remain represented");
  }
  {
    ParseResult result = parseSource("unclosed.zn", R"(fun broken(
fun good() -> I32 {
    return 1
}
)");
    expect(!result.accepted(), "unclosed signature should diagnose");
    expect(findFunction(result.file, "good") != nullptr,
           "recovery must not swallow the declaration after a broken signature");
  }
  {
    ParseResult result = parseSource("missing.zn", R"(
fun f() {
    let x =
    let y = 2
    return y
}
)");
    expect(!result.accepted(), "missing initializer should diagnose");
    const FunctionDecl *function = findFunction(result.file, "f");
    expect(function != nullptr && function->body != nullptr,
           "function with broken binding");
    expect(function->body->statements.size() == 3,
           "following statements must not be swallowed");
    const auto *broken =
        std::get_if<BindingStatement>(&function->body->statements[0]->node);
    expect(broken != nullptr && broken->initializer != nullptr &&
               std::holds_alternative<InvalidExpr>(broken->initializer->node),
           "missing expression must be an explicit error node");
    const auto *second =
        std::get_if<BindingStatement>(&function->body->statements[1]->node);
    expect(second != nullptr && second->initializer != nullptr &&
               std::holds_alternative<LiteralExpr>(
                   second->initializer->node),
           "later binding remains parsed");
  }
  {
    ParseResult result = parseSource("interp.zn", R"(
fun f() {
    return "x={}"
}
)");
    expect(!result.accepted(), "empty interpolation should diagnose");
  }
  {
    ParseResult result = parseSource("emptyMatch.zn", R"(
fun f(x: I32) -> I32 {
    return match x {}
}
)");
    expect(!result.accepted(), "match requires at least one arm");
  }
  {
    ParseResult result = parseSource("fnKeyword.zn", R"(
fn rejected() {}
)");
    expect(!result.accepted(), "'fn' is not a function keyword; only 'fun'");
  }
}

std::vector<std::filesystem::path>
collectZnFiles(const std::filesystem::path &directory) {
  std::vector<std::filesystem::path> files;
  if (!std::filesystem::exists(directory))
    return files;
  for (const auto &entry :
       std::filesystem::recursive_directory_iterator(directory)) {
    if (entry.is_regular_file() && entry.path().extension() == ".zn")
      files.push_back(entry.path());
  }
  std::sort(files.begin(), files.end());
  return files;
}

std::string readFile(const std::filesystem::path &path) {
  std::ifstream input(path, std::ios::binary);
  if (!input)
    throw TestFailure("cannot read " + path.string());
  std::ostringstream buffer;
  buffer << input.rdbuf();
  return buffer.str();
}

void parseCorpusDirectory(const std::filesystem::path &directory,
                          std::size_t &fileCount,
                          std::size_t &itemCount) {
  const std::vector<std::filesystem::path> files = collectZnFiles(directory);
  for (const auto &path : files) {
    const std::string source = readFile(path);
    ParseResult result =
        parseSource(std::filesystem::relative(path, ZENO_SOURCE_DIR).string(),
                    source);
    ++fileCount;
    itemCount += result.file.items.size();
    if (!result.accepted()) {
      std::ostringstream message;
      message << "syntax diagnostics while parsing " << path.string() << ":";
      for (const auto &diagnostic : result.diagnostics) {
        message << "\n  " << syntaxDiagnosticCodeName(diagnostic.code) << " "
                << diagnostic.span.begin.line << ":"
                << diagnostic.span.begin.column << "-"
                << diagnostic.span.end.line << ":"
                << diagnostic.span.end.column << " "
                << diagnostic.message;
      }
      throw TestFailure(message.str());
    }
  }
}

void expectGoldenSnapshot(std::string_view label, const std::string &actual,
                          const std::string &expected) {
  if (actual == expected)
    return;
  std::istringstream actualStream(actual);
  std::istringstream expectedStream(expected);
  std::string actualLine;
  std::string expectedLine;
  std::size_t lineNumber = 1;
  while (true) {
    const bool hasActual = static_cast<bool>(std::getline(actualStream, actualLine));
    const bool hasExpected =
        static_cast<bool>(std::getline(expectedStream, expectedLine));
    if (!hasActual && !hasExpected)
      break;
    if (!hasActual || !hasExpected || actualLine != expectedLine) {
      std::ostringstream message;
      message << "golden snapshot mismatch for " << label << " at line "
              << lineNumber << "\n  expected: "
              << (hasExpected ? expectedLine : std::string("<eof>"))
              << "\n  actual:   "
              << (hasActual ? actualLine : std::string("<eof>"));
      throw TestFailure(message.str());
    }
    ++lineNumber;
  }
  throw TestFailure("golden snapshot mismatch for " + std::string(label));
}

void testGoldenSnapshots() {
  const std::filesystem::path root =
      std::filesystem::path(ZENO_SOURCE_DIR) / "compiler" / "stage0" /
      "tests" / "fixtures" / "frontend";
  auto checkDirectory = [&](std::string_view subdirectory, bool negative) {
    const std::filesystem::path directory = root / subdirectory;
    const std::vector<std::filesystem::path> files =
        collectZnFiles(directory);
    expect(!files.empty(), "golden fixture directory must not be empty");
    for (const auto &path : files) {
      const std::string relative =
          std::filesystem::relative(path, ZENO_SOURCE_DIR).generic_string();
      const ParseResult result = parseSource(relative, readFile(path));
      if (negative) {
        expect(!result.accepted(),
               "negative golden fixture must report diagnostics: " +
                   path.filename().string());
      } else {
        expect(result.accepted(),
               "positive golden fixture must parse cleanly: " +
                   path.filename().string());
      }
      std::filesystem::path astPath = path;
      astPath.replace_extension(".ast");
      std::filesystem::path diagPath = path;
      diagPath.replace_extension(".diag");
      expect(std::filesystem::is_regular_file(astPath),
             "missing AST golden snapshot: " + astPath.filename().string());
      expect(std::filesystem::is_regular_file(diagPath),
             "missing diagnostic golden snapshot: " +
                 diagPath.filename().string());
      expectGoldenSnapshot(astPath.filename().string(),
                           dumpSourceAst(result.file), readFile(astPath));
      expectGoldenSnapshot(diagPath.filename().string(),
                           dumpSyntaxDiagnostics(result.diagnostics),
                           readFile(diagPath));
    }
  };
  checkDirectory("positive", false);
  checkDirectory("negative", true);
}

void testRepositoryCorpus() {
  const std::filesystem::path root = ZENO_SOURCE_DIR;
  std::size_t fileCount = 0;
  std::size_t itemCount = 0;
  const std::filesystem::path libraryDir = root / "lib" / "zeno";
  const std::filesystem::path examplesDir = root / "examples";
  const std::filesystem::path passDir = root / "tests" / "spec" / "compile-pass";
  const std::filesystem::path failDir = root / "tests" / "spec" / "compile-fail";
  parseCorpusDirectory(libraryDir, fileCount, itemCount);
  parseCorpusDirectory(examplesDir, fileCount, itemCount);
  parseCorpusDirectory(passDir, fileCount, itemCount);
  const std::size_t requiredPassFiles = fileCount;
  // Stage 1 纯 Zeno 前端在 M1 接通前先纳入语法回归语料。
  const std::filesystem::path stage1Dir = root / "compiler" / "stage1" / "src";
  parseCorpusDirectory(stage1Dir, fileCount, itemCount);
  // Compile-fail samples are semantically rejected but syntactically valid.
  parseCorpusDirectory(failDir, fileCount, itemCount);
  expect(requiredPassFiles >= 40,
         "expected at least 40 library/example/compile-pass files");
  expect(fileCount >= requiredPassFiles + 15,
         "expected compile-fail syntax samples");
  expect(itemCount >= 100, "expected a non-trivial number of declarations");
}

} // namespace

int main() {
  try {
    testLexerTokens();
    testAwaitPrefix();
    testReturnTypeFromAndViews();
    testExampleHoleAndExpect();
    testAnnotationsAndIsImplication();
    testStructLiteralBaseAndClosures();
    testInterpolationExpressionAndCharCalls();
    testAdditionalGrammarProductions();
    testDocComments();
    testErrorRecovery();
    testGoldenSnapshots();
    testRepositoryCorpus();
    std::cout << "frontend tests passed\n";
    return 0;
  } catch (const TestFailure &failure) {
    std::cerr << "test failure: " << failure.what() << "\n";
    return 1;
  } catch (const std::exception &error) {
    std::cerr << "unexpected exception: " << error.what() << "\n";
    return 1;
  }
}
