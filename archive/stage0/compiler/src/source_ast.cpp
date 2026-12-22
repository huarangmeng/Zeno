#include "source_ast.h"

#include <cstdint>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

namespace zeno::stage0::frontend {
namespace {

template <typename... Ts> struct Overloaded : Ts... {
  using Ts::operator()...;
};
template <typename... Ts> Overloaded(Ts...) -> Overloaded<Ts...>;

std::string spanText(const SourceSpan &span) {
  std::ostringstream out;
  out << "@" << span.begin.line << ":" << span.begin.column << "-"
      << span.end.line << ":" << span.end.column;
  return out.str();
}

std::string boolText(bool value) { return value ? "true" : "false"; }

std::string escapeText(std::string_view text) {
  std::ostringstream out;
  for (const unsigned char c : text) {
    switch (c) {
    case '\\':
      out << "\\\\";
      break;
    case '"':
      out << "\\\"";
      break;
    case '\n':
      out << "\\n";
      break;
    case '\r':
      out << "\\r";
      break;
    case '\t':
      out << "\\t";
      break;
    default:
      if (c < 0x20 || c == 0x7F) {
        out << "\\x" << std::hex << std::setw(2) << std::setfill('0')
            << static_cast<unsigned>(c) << std::dec;
      } else {
        out << static_cast<char>(c);
      }
      break;
    }
  }
  return out.str();
}

std::string floatText(double value) {
  std::ostringstream out;
  out << std::setprecision(17) << value;
  return out.str();
}

std::string literalText(const Literal &literal) {
  std::ostringstream out;
  switch (literal.kind) {
  case Literal::Kind::Integer:
    out << "Integer(" << literal.integerValue << ")";
    break;
  case Literal::Kind::Float:
    out << "Float(" << floatText(literal.floatValue) << ")";
    break;
  case Literal::Kind::Boolean:
    out << "Boolean(" << (literal.boolValue ? "true" : "false") << ")";
    break;
  case Literal::Kind::Character: {
    out << "Character(U+" << std::uppercase << std::hex << std::setw(4)
        << std::setfill('0') << static_cast<std::uint32_t>(literal.charValue)
        << std::dec << std::nouppercase << ")";
    break;
  }
  case Literal::Kind::String:
    out << "String(\"" << escapeText(literal.stringValue) << "\")";
    break;
  }
  if (!literal.suffix.empty())
    out << " suffix=\"" << literal.suffix << "\"";
  return out.str();
}

std::string pathText(const std::vector<Identifier> &path) {
  std::string result;
  for (std::size_t index = 0; index < path.size(); ++index) {
    if (index != 0)
      result.push_back('.');
    result += path[index].name;
  }
  return result;
}

std::string visibilityText(Visibility visibility) {
  switch (visibility) {
  case Visibility::Private:
    return "private";
  case Visibility::Package:
    return "pkg";
  case Visibility::Public:
    return "pub";
  }
  return "private";
}

std::string accessText(AccessMode mode) {
  switch (mode) {
  case AccessMode::Read:
    return "read";
  case AccessMode::Mut:
    return "mut";
  case AccessMode::Move:
    return "move";
  }
  return "read";
}

std::string accessText(const std::optional<AccessMode> &mode) {
  return mode ? accessText(*mode) : "none";
}

std::string viewText(ViewKind view) {
  switch (view) {
  case ViewKind::None:
    return "none";
  case ViewKind::Shared:
    return "shared";
  case ViewKind::Mutable:
    return "mutable";
  }
  return "none";
}

std::string unaryText(UnaryOperator op) {
  switch (op) {
  case UnaryOperator::LogicalNot:
    return "!";
  case UnaryOperator::Negate:
    return "-";
  case UnaryOperator::BitwiseNot:
    return "~";
  }
  return "?";
}

std::string binaryText(BinaryOperator op) {
  switch (op) {
  case BinaryOperator::Add:
    return "+";
  case BinaryOperator::Subtract:
    return "-";
  case BinaryOperator::Multiply:
    return "*";
  case BinaryOperator::Divide:
    return "/";
  case BinaryOperator::Remainder:
    return "%";
  case BinaryOperator::AddWrapping:
    return "+%";
  case BinaryOperator::SubtractWrapping:
    return "-%";
  case BinaryOperator::MultiplyWrapping:
    return "*%";
  case BinaryOperator::ShiftLeft:
    return "<<";
  case BinaryOperator::ShiftRight:
    return ">>";
  case BinaryOperator::BitAnd:
    return "&";
  case BinaryOperator::BitXor:
    return "^";
  case BinaryOperator::BitOr:
    return "|";
  case BinaryOperator::RangeExclusive:
    return "..";
  case BinaryOperator::RangeInclusive:
    return "..=";
  case BinaryOperator::Less:
    return "<";
  case BinaryOperator::LessEqual:
    return "<=";
  case BinaryOperator::Greater:
    return ">";
  case BinaryOperator::GreaterEqual:
    return ">=";
  case BinaryOperator::Equal:
    return "==";
  case BinaryOperator::NotEqual:
    return "!=";
  case BinaryOperator::LogicalAnd:
    return "&&";
  case BinaryOperator::LogicalOr:
    return "||";
  case BinaryOperator::Implication:
    return "==>";
  }
  return "?";
}

std::string assignText(AssignOperator op) {
  switch (op) {
  case AssignOperator::Assign:
    return "=";
  case AssignOperator::Add:
    return "+=";
  case AssignOperator::Subtract:
    return "-=";
  case AssignOperator::Multiply:
    return "*=";
  case AssignOperator::Divide:
    return "/=";
  case AssignOperator::Remainder:
    return "%=";
  case AssignOperator::AddWrapping:
    return "+%=";
  case AssignOperator::SubtractWrapping:
    return "-%=";
  case AssignOperator::MultiplyWrapping:
    return "*%=";
  case AssignOperator::BitAnd:
    return "&=";
  case AssignOperator::BitOr:
    return "|=";
  case AssignOperator::BitXor:
    return "^=";
  case AssignOperator::ShiftLeft:
    return "<<=";
  case AssignOperator::ShiftRight:
    return ">>=";
  }
  return "?";
}

std::string payloadText(PatternPayloadKind kind) {
  switch (kind) {
  case PatternPayloadKind::None:
    return "none";
  case PatternPayloadKind::Positional:
    return "positional";
  case PatternPayloadKind::Struct:
    return "struct";
  }
  return "none";
}

std::string variantPayloadText(EnumVariant::PayloadKind kind) {
  switch (kind) {
  case EnumVariant::PayloadKind::None:
    return "none";
  case EnumVariant::PayloadKind::Positional:
    return "positional";
  case EnumVariant::PayloadKind::NamedFields:
    return "fields";
  }
  return "none";
}

class AstDumper {
public:
  std::string run(const SourceFile &file) {
    line(0, "SourceFile");
    docs(1, file.docs, "ModuleDoc");
    for (const auto &use : file.uses)
      useDecl(1, use);
    for (const auto &declaration : file.items)
      item(1, declaration);
    return out_.str();
  }

private:
  std::ostringstream out_;

  static std::string label(std::string_view role, std::string text) {
    if (!role.empty()) {
      std::string prefixed;
      prefixed.reserve(role.size() + 2 + text.size());
      prefixed.append(role);
      prefixed.append(": ");
      prefixed.append(text);
      return prefixed;
    }
    return text;
  }

  void line(int indent, const std::string &text) {
    out_ << std::string(static_cast<std::size_t>(indent) * 2, ' ') << text
         << '\n';
  }

  void docs(int indent, const std::vector<DocComment> &items,
            std::string_view labelName = "Doc") {
    for (const auto &entry : items)
      line(indent, std::string(labelName) + " \"" + escapeText(entry.text) +
                       "\" " + spanText(entry.span));
  }

  void annotations(int indent, const std::vector<Annotation> &items) {
    for (const auto &entry : items)
      annotation(indent, entry);
  }

  void annotation(int indent, const Annotation &entry) {
    line(indent, "Annotation @" + entry.name.name + " " +
                     spanText(entry.span));
    for (const auto &argument : entry.arguments)
      expr(indent + 1, *argument, "arg");
  }

  void genericArgument(int indent, const GenericArgument &argument,
                       std::string_view role = {}) {
    switch (argument.kind) {
    case GenericArgument::Kind::Type:
      line(indent, label(role, "Argument kind=type " +
                                   spanText(argument.span)));
      if (argument.type)
        type(indent + 1, *argument.type, "type");
      return;
    case GenericArgument::Kind::Literal:
      line(indent, label(role, "Argument kind=literal " +
                                    literalText(argument.literal) + " " +
                                    spanText(argument.span)));
      return;
    case GenericArgument::Kind::ConstExpression:
      line(indent, label(role, "Argument kind=constExpr " +
                                    spanText(argument.span)));
      if (argument.expression)
        expr(indent + 1, *argument.expression, "value");
      return;
    }
  }

  void returnType(int indent, const ReturnType &result,
                  std::string_view role = {}) {
    line(indent, label(role, "Return " + spanText(result.span) +
                                 " mut=" + boolText(result.isMutable)));
    if (result.type)
      type(indent + 1, *result.type, "type");
    for (const auto &source : result.from)
      line(indent + 1, "from " + pathText(source.segments) + " " +
                           spanText(source.span));
  }

  void type(int indent, const TypeNode &node, std::string_view role = {}) {
    std::visit(
        Overloaded{
            [&](const InvalidType &) {
              line(indent, label(role, "Type " + spanText(node.span) +
                                           " Invalid"));
            },
            [&](const NamedType &named) {
              line(indent, label(role, "Type " + spanText(node.span) +
                                           " Named path=" +
                                           pathText(named.path) +
                                           " args=" +
                                           boolText(named.hasArguments)));
              for (const auto &argument : named.arguments)
                genericArgument(indent + 1, argument, "arg");
            },
            [&](const DynType &dyn) {
              line(indent, label(role, "Type " + spanText(node.span) +
                                           " Dyn path=" +
                                           pathText(dyn.named.path)));
              for (const auto &argument : dyn.named.arguments)
                genericArgument(indent + 1, argument, "arg");
            },
            [&](const TupleType &tuple) {
              line(indent, label(role, "Type " + spanText(node.span) +
                                           " Tuple"));
              for (const auto &element : tuple.elements)
                type(indent + 1, *element, "element");
            },
            [&](const FunctionType &function) {
              line(indent, label(role, "Type " + spanText(node.span) +
                                           " Function"));
              for (const auto &parameter : function.parameters) {
                line(indent + 1,
                     "param access=" + accessText(parameter.access) +
                         " name=" +
                         (parameter.name ? parameter.name->name : std::string{}) +
                         " " + spanText(parameter.span));
                if (parameter.type)
                  type(indent + 2, *parameter.type, "type");
              }
              if (function.returnType)
                returnType(indent + 1, *function.returnType, "return");
            },
        },
        node.node);
  }

  void genericParameter(int indent, const GenericParameter &parameter,
                        std::string_view role = {}) {
    line(indent, label(role, "Generic kind=" +
                                 std::string(parameter.kind ==
                                                     GenericParameter::Kind::Const
                                                 ? "const"
                                                 : "type") +
                                 " name=" + parameter.name.name + " " +
                                 spanText(parameter.span)));
    for (const auto &bound : parameter.bounds)
      type(indent + 1, *bound, "bound");
    if (parameter.defaultType)
      type(indent + 1, *parameter.defaultType, "default");
    if (parameter.constType)
      type(indent + 1, *parameter.constType, "constType");
  }

  void signature(int indent, const FunctionSignature &fn,
                 std::string_view role = {}) {
    line(indent, label(role, "Signature name=" + fn.name.name + " " +
                                 spanText(fn.span)));
    for (const auto &generic : fn.generics)
      genericParameter(indent + 1, generic, "generic");
    for (const auto &parameter : fn.parameters) {
      line(indent + 1,
           "param access=" + accessText(parameter.access) +
               " self=" + boolText(parameter.isSelf) +
               " name=" + parameter.name.name + " " +
               spanText(parameter.span));
      if (parameter.type)
        type(indent + 2, *parameter.type, "type");
    }
    if (fn.returnType.present())
      returnType(indent + 1, fn.returnType, "return");
    else
      line(indent + 1, "return: none");
  }

  void function(int indent, const FunctionDecl &decl,
                std::string_view role = {}) {
    line(indent, label(role, "Function vis=" +
                                 visibilityText(decl.visibility) +
                                 " const=" + boolText(decl.isConst) +
                                 " async=" + boolText(decl.isAsync) + " " +
                                 spanText(decl.span)));
    signature(indent + 1, decl.signature);
    if (decl.body)
      block(indent + 1, *decl.body, "body");
    else
      line(indent + 1, "body: none");
  }

  void pattern(int indent, const Pattern &node, std::string_view role = {}) {
    std::visit(
        Overloaded{
            [&](const InvalidPattern &) {
              line(indent, label(role, "Pattern " + spanText(node.span) +
                                           " Invalid"));
            },
            [&](const WildcardPattern &) {
              line(indent, label(role, "Pattern " + spanText(node.span) +
                                           " Wildcard"));
            },
            [&](const BindingPattern &binding) {
              line(indent, label(role, "Pattern " + spanText(node.span) +
                                           " Binding name=" +
                                           binding.name.name));
            },
            [&](const LiteralPattern &literal) {
              line(indent, label(role, "Pattern " + spanText(node.span) +
                                           " Literal " +
                                           literalText(literal.literal)));
            },
            [&](const RangePattern &range) {
              line(indent, label(role, "Pattern " + spanText(node.span) +
                                           " Range inclusive=" +
                                           boolText(range.inclusive)));
              line(indent + 1, "lower: " + literalText(range.lower));
              line(indent + 1, "upper: " + literalText(range.upper));
            },
            [&](const TuplePattern &tuple) {
              line(indent, label(role, "Pattern " + spanText(node.span) +
                                           " Tuple"));
              for (const auto &element : tuple.elements)
                pattern(indent + 1, *element, "element");
            },
            [&](const PathPattern &path) {
              line(indent, label(role, "Pattern " + spanText(node.span) +
                                           " Path relative=" +
                                           boolText(path.relative) +
                                           " path=" + pathText(path.path) +
                                           " payload=" +
                                           payloadText(path.payloadKind)));
              for (const auto &element : path.positional)
                pattern(indent + 1, *element, "payload");
              for (const auto &field : path.fields) {
                line(indent + 1, "field " + field.name.name + " " +
                                     spanText(field.span));
                if (field.pattern)
                  pattern(indent + 2, *field.pattern, "pattern");
              }
            },
            [&](const OrPattern &orPattern) {
              line(indent, label(role, "Pattern " + spanText(node.span) +
                                           " Or"));
              for (const auto &alternative : orPattern.alternatives)
                pattern(indent + 1, *alternative, "alternative");
            },
        },
        node.node);
  }

  void expr(int indent, const Expr &node, std::string_view role = {}) {
    std::visit(
        Overloaded{
            [&](const InvalidExpr &) {
              line(indent,
                   label(role, "Expr " + spanText(node.span) + " Invalid"));
            },
            [&](const LiteralExpr &literal) {
              line(indent, label(role, "Expr " + spanText(node.span) +
                                           " Literal " +
                                           literalText(literal.literal)));
            },
            [&](const StringLiteralExpr &stringLiteral) {
              line(indent, label(role, "Expr " + spanText(node.span) +
                                           " String interpolation=" +
                                           boolText(stringLiteral.hasInterpolation)));
              for (const auto &part : stringLiteral.parts) {
                if (part.interpolation) {
                  line(indent + 1, "interpolation format=\"" +
                                       escapeText(part.format) + "\" " +
                                       spanText(part.span));
                  if (part.expression)
                    expr(indent + 2, *part.expression, "expression");
                } else {
                  line(indent + 1,
                       "literal \"" + escapeText(part.text) + "\" " +
                           spanText(part.span));
                }
              }
            },
            [&](const NameExpr &name) {
              line(indent, label(role, "Expr " + spanText(node.span) +
                                           " Name " + name.name.name));
            },
            [&](const EnumShortExpr &shortExpr) {
              line(indent, label(role, "Expr " + spanText(node.span) +
                                           " EnumShort ." +
                                           shortExpr.name.name));
            },
            [&](const HoleExpr &hole) {
              line(indent, label(role, "Expr " + spanText(node.span) +
                                           " Hole" +
                                           (hole.name ? " name=" +
                                                            hole.name->name
                                                      : std::string{})));
            },
            [&](const TupleExpr &tuple) {
              line(indent,
                   label(role, "Expr " + spanText(node.span) + " Tuple"));
              for (const auto &element : tuple.elements)
                expr(indent + 1, *element, "element");
            },
            [&](const ParenExpr &parenthesized) {
              line(indent,
                   label(role, "Expr " + spanText(node.span) + " Paren"));
              expr(indent + 1, *parenthesized.expression, "value");
            },
            [&](const ArrayExpr &array) {
              line(indent,
                   label(role, "Expr " + spanText(node.span) + " Array"));
              for (const auto &element : array.elements)
                expr(indent + 1, *element, "element");
            },
            [&](const CallExpr &call) {
              line(indent,
                   label(role, "Expr " + spanText(node.span) + " Call"));
              expr(indent + 1, *call.callee, "callee");
              for (const auto &argument : call.arguments)
                expr(indent + 1, *argument, "arg");
            },
            [&](const FieldExpr &field) {
              line(indent, label(role, "Expr " + spanText(node.span) +
                                           " Field " +
                                           (field.tupleIndex
                                                ? "tupleIndex=" +
                                                      std::to_string(
                                                          field.tupleIndexValue)
                                                : "name=" + field.name.name)));
              expr(indent + 1, *field.object, "object");
            },
            [&](const IndexExpr &indexed) {
              line(indent,
                   label(role, "Expr " + spanText(node.span) + " Index"));
              expr(indent + 1, *indexed.object, "object");
              expr(indent + 1, *indexed.index, "index");
            },
            [&](const TryExpr &tried) {
              line(indent,
                   label(role, "Expr " + spanText(node.span) + " Try"));
              expr(indent + 1, *tried.operand, "operand");
            },
            [&](const CastExpr &cast) {
              line(indent,
                   label(role, "Expr " + spanText(node.span) + " Cast"));
              expr(indent + 1, *cast.operand, "operand");
              type(indent + 1, *cast.type, "type");
            },
            [&](const UnaryExpr &unary) {
              line(indent, label(role, "Expr " + spanText(node.span) +
                                           " Unary " + unaryText(unary.op)));
              expr(indent + 1, *unary.operand, "operand");
            },
            [&](const BinaryExpr &binary) {
              line(indent, label(role, "Expr " + spanText(node.span) +
                                           " Binary " + binaryText(binary.op)));
              expr(indent + 1, *binary.left, "left");
              expr(indent + 1, *binary.right, "right");
            },
            [&](const IsExpr &isExpr) {
              line(indent,
                   label(role, "Expr " + spanText(node.span) + " Is"));
              expr(indent + 1, *isExpr.expression, "expression");
              pattern(indent + 1, *isExpr.pattern, "pattern");
            },
            [&](const AwaitExpr &awaitExpr) {
              line(indent,
                   label(role, "Expr " + spanText(node.span) + " Await"));
              expr(indent + 1, *awaitExpr.operand, "operand");
            },
            [&](const AccessExpr &access) {
              line(indent, label(role, "Expr " + spanText(node.span) +
                                           " Access " +
                                           accessText(access.access)));
              expr(indent + 1, *access.place, "place");
            },
            [&](const GenericArgsExpr &generic) {
              line(indent,
                   label(role, "Expr " + spanText(node.span) + " Turbofish"));
              expr(indent + 1, *generic.base, "base");
              for (const auto &argument : generic.arguments)
                genericArgument(indent + 1, argument, "arg");
            },
            [&](const ClosureExpr &closure) {
              line(indent, label(role, "Expr " + spanText(node.span) +
                                           " Closure captureList=" +
                                           boolText(closure.hasCaptureList)));
              for (const auto &parameter : closure.parameters) {
                line(indent + 1,
                     "param access=" + accessText(parameter.access) +
                         " name=" + parameter.name.name + " " +
                         spanText(parameter.span));
                if (parameter.type)
                  type(indent + 2, *parameter.type, "type");
              }
              for (const auto &capture : closure.captures)
                line(indent + 1,
                     "capture move=" + boolText(capture.moveCapture) +
                         " name=" + capture.name.name);
              if (closure.body)
                expr(indent + 1, *closure.body, "body");
            },
            [&](const StructLiteralExpr &literal) {
              line(indent, label(role, "Expr " + spanText(node.span) +
                                           " StructLiteral"));
              type(indent + 1, *literal.type, "type");
              if (literal.base) {
                line(indent + 1,
                     "base access=" + accessText(literal.base->access) + " " +
                         spanText(literal.base->span));
                expr(indent + 2, *literal.base->expression, "value");
              }
              for (const auto &entry : literal.entries) {
                line(indent + 1,
                     std::string("entry key=") +
                         (entry.key.relative ? "." : "") +
                         entry.key.name.name + " shorthand=" +
                         boolText(entry.shorthand) + " " +
                         spanText(entry.span));
                if (entry.value)
                  expr(indent + 2, *entry.value, "value");
              }
            },
            [&](const IfExpr &ifExpr) {
              line(indent,
                   label(role, "Expr " + spanText(node.span) + " If"));
              if (ifExpr.condition)
                expr(indent + 1, *ifExpr.condition, "condition");
              if (ifExpr.thenBlock)
                block(indent + 1, *ifExpr.thenBlock, "then");
              if (ifExpr.elseBlock)
                block(indent + 1, *ifExpr.elseBlock, "else");
              if (ifExpr.elseIf)
                expr(indent + 1, *ifExpr.elseIf, "elseIf");
            },
            [&](const MatchExpr &matchExpr) {
              line(indent, label(role, "Expr " + spanText(node.span) +
                                           " Match access=" +
                                           accessText(matchExpr.access)));
              if (matchExpr.scrutinee)
                expr(indent + 1, *matchExpr.scrutinee, "scrutinee");
              for (const auto &arm : matchExpr.arms) {
                line(indent + 1, "arm " + spanText(arm.span));
                if (arm.pattern)
                  pattern(indent + 2, *arm.pattern, "pattern");
                if (arm.guard)
                  expr(indent + 2, *arm.guard, "guard");
                if (arm.body)
                  expr(indent + 2, *arm.body, "body");
                if (arm.statementBody)
                  statement(indent + 2, *arm.statementBody, "statement");
              }
            },
            [&](const LoopExpr &loop) {
              line(indent, label(role, "Expr " + spanText(node.span) +
                                           " Loop" +
                                           (loop.label
                                                ? " label=" + loop.label->name
                                                : std::string{})));
              if (loop.body)
                block(indent + 1, *loop.body, "body");
            },
            [&](const TrustBlockExpr &trust) {
              line(indent, label(role, "Expr " + spanText(node.span) +
                                           " TrustBlock"));
              if (trust.body)
                block(indent + 1, *trust.body, "body");
            },
            [&](const BlockExpr &blockExpr) {
              line(indent, label(role, "Expr " + spanText(node.span) +
                                           " BlockExpr"));
              if (blockExpr.block)
                block(indent + 1, *blockExpr.block, "body");
            },
        },
        node.node);
  }

  void statement(int indent, const Statement &node,
                 std::string_view role = {}) {
    std::visit(
        Overloaded{
            [&](const InvalidStatement &) {
              line(indent, label(role, "Statement " + spanText(node.span) +
                                           " Invalid"));
            },
            [&](const ExpressionStatement &expression) {
              line(indent, label(role, "Statement " + spanText(node.span) +
                                           " Expression"));
              if (expression.expression)
                expr(indent + 1, *expression.expression, "value");
            },
            [&](const AssignmentStatement &assignment) {
              line(indent, label(role, "Statement " + spanText(node.span) +
                                           " Assignment " +
                                           assignText(assignment.op)));
              if (assignment.target)
                expr(indent + 1, *assignment.target, "target");
              if (assignment.value)
                expr(indent + 1, *assignment.value, "value");
            },
            [&](const BindingStatement &binding) {
              line(indent, label(role, "Statement " + spanText(node.span) +
                                           " Binding " +
                                           (binding.mutableBinding ? "var"
                                                                   : "let")));
              if (binding.pattern)
                pattern(indent + 1, *binding.pattern, "pattern");
              if (binding.type)
                type(indent + 1, *binding.type, "type");
              if (binding.initializer)
                expr(indent + 1, *binding.initializer, "initializer");
            },
            [&](const ConstantStatement &constant) {
              line(indent, label(role, "Statement " + spanText(node.span) +
                                           " Constant name=" +
                                           constant.name.name));
              if (constant.type)
                type(indent + 1, *constant.type, "type");
              if (constant.value)
                expr(indent + 1, *constant.value, "value");
            },
            [&](const ReturnStatement &ret) {
              line(indent, label(role, "Statement " + spanText(node.span) +
                                           " Return"));
              if (ret.value)
                expr(indent + 1, *ret.value, "value");
            },
            [&](const BreakStatement &brk) {
              line(indent, label(role, "Statement " + spanText(node.span) +
                                           " Break" +
                                           (brk.label
                                                ? " label=" + brk.label->name
                                                : std::string{})));
              if (brk.value)
                expr(indent + 1, *brk.value, "value");
            },
            [&](const ContinueStatement &cont) {
              line(indent, label(role, "Statement " + spanText(node.span) +
                                           " Continue" +
                                           (cont.label ? " label=" +
                                                             cont.label->name
                                                       : std::string{})));
            },
            [&](const ExpectStatement &expectation) {
              line(indent, label(role, "Statement " + spanText(node.span) +
                                           " Expect"));
              if (expectation.expression)
                expr(indent + 1, *expectation.expression, "value");
            },
            [&](const WhileStatement &whileStatement) {
              line(indent, label(role, "Statement " + spanText(node.span) +
                                           " While" +
                                           (whileStatement.label
                                                ? " label=" +
                                                      whileStatement.label->name
                                                : std::string{})));
              if (whileStatement.condition)
                expr(indent + 1, *whileStatement.condition, "condition");
              if (whileStatement.body)
                block(indent + 1, *whileStatement.body, "body");
            },
            [&](const ForStatement &forStatement) {
              line(indent, label(role, "Statement " + spanText(node.span) +
                                           " For access=" +
                                           accessText(forStatement.access) +
                                           (forStatement.label
                                                ? " label=" +
                                                      forStatement.label->name
                                                : std::string{})));
              if (forStatement.pattern)
                pattern(indent + 1, *forStatement.pattern, "pattern");
              if (forStatement.iterable)
                expr(indent + 1, *forStatement.iterable, "iterable");
              if (forStatement.body)
                block(indent + 1, *forStatement.body, "body");
            },
        },
        node.node);
  }

  void block(int indent, const Block &node, std::string_view role = {}) {
    line(indent, label(role, "Block " + spanText(node.span)));
    for (const auto &entry : node.statements)
      statement(indent + 1, *entry, "statement");
  }

  void constantDecl(int indent, const ConstantDecl &decl,
                    std::string_view role = {}) {
    line(indent, label(role, "ConstantDecl vis=" +
                                 visibilityText(decl.visibility) +
                                 " name=" + decl.name.name + " " +
                                 spanText(decl.span)));
    if (decl.type)
      type(indent + 1, *decl.type, "type");
    if (decl.value)
      expr(indent + 1, *decl.value, "value");
  }

  void interfaceDecl(int indent, const InterfaceDecl &decl,
                     std::string_view role = {}) {
    line(indent, label(role, "Interface vis=" +
                                 visibilityText(decl.visibility) +
                                 " name=" + decl.name.name + " " +
                                 spanText(decl.span)));
    for (const auto &generic : decl.generics)
      genericParameter(indent + 1, generic, "generic");
    for (const auto &trait : decl.supertraits)
      type(indent + 1, *trait, "super");
    for (const auto &member : decl.members) {
      line(indent + 1, "member " + spanText(member.span));
      docs(indent + 2, member.docs);
      annotations(indent + 2, member.annotations);
      std::visit(
          Overloaded{
              [&](const AssociatedType &associated) {
                line(indent + 2, "AssociatedType name=" +
                                     associated.name.name + " " +
                                     spanText(associated.span));
                for (const auto &bound : associated.bounds)
                  type(indent + 3, *bound, "bound");
              },
              [&](const FunctionDecl &function) {
                this->function(indent + 2, function, "method");
              },
          },
          member.declaration);
    }
  }

  void implDecl(int indent, const ImplDecl &decl,
                std::string_view role = {}) {
    line(indent, label(role, "Impl trust=" + boolText(decl.isTrust) + " " +
                                 spanText(decl.span)));
    for (const auto &generic : decl.generics)
      genericParameter(indent + 1, generic, "generic");
    if (decl.trait)
      type(indent + 1, *decl.trait, "trait");
    if (decl.type)
      type(indent + 1, *decl.type, "type");
    for (const auto &member : decl.members) {
      line(indent + 1, "member " + spanText(member.span));
      docs(indent + 2, member.docs);
      annotations(indent + 2, member.annotations);
      std::visit(
          Overloaded{
              [&](const FunctionDecl &function) {
                this->function(indent + 2, function, "method");
              },
              [&](const ConstantDecl &constant) {
                constantDecl(indent + 2, constant, "constant");
              },
              [&](const ImplTypeAlias &alias) {
                line(indent + 2, "ImplTypeAlias name=" + alias.name.name +
                                     " " + spanText(alias.span));
                type(indent + 3, *alias.type, "type");
              },
              [&](const DestroyDecl &destroy) {
                line(indent + 2,
                     "Destroy " + spanText(destroy.span));
                if (destroy.body)
                  block(indent + 3, *destroy.body, "body");
              },
          },
          member.declaration);
    }
  }

  void item(int indent, const Item &entry) {
    line(indent, "Item " + spanText(entry.span));
    docs(indent + 1, entry.docs);
    annotations(indent + 1, entry.annotations);
    std::visit(
        Overloaded{
            [&](const FunctionDecl &decl) {
              function(indent + 1, decl, "declaration");
            },
            [&](const RecordDecl &decl) {
              line(indent + 1, "Record vis=" +
                                   visibilityText(decl.visibility) +
                                   " copy=" + boolText(decl.isCopy) +
                                   " view=" + viewText(decl.view) +
                                   " name=" + decl.name.name + " " +
                                   spanText(decl.span));
              for (const auto &generic : decl.generics)
                genericParameter(indent + 2, generic, "generic");
              for (const auto &field : decl.fields) {
                line(indent + 2, "field vis=" +
                                     visibilityText(field.visibility) +
                                     " name=" + field.name.name + " " +
                                     spanText(field.span));
                docs(indent + 3, field.docs);
                type(indent + 3, *field.type, "type");
              }
            },
            [&](const EnumDecl &decl) {
              line(indent + 1, "Enum vis=" +
                                   visibilityText(decl.visibility) +
                                   " copy=" + boolText(decl.isCopy) +
                                   " name=" + decl.name.name + " " +
                                   spanText(decl.span));
              for (const auto &generic : decl.generics)
                genericParameter(indent + 2, generic, "generic");
              for (const auto &variant : decl.variants) {
                line(indent + 2, "variant name=" + variant.name.name +
                                     " payload=" +
                                     variantPayloadText(variant.payloadKind) +
                                     " " + spanText(variant.span));
                docs(indent + 3, variant.docs);
                for (const auto &typeNode : variant.positional)
                  type(indent + 3, *typeNode, "type");
                for (const auto &field : variant.fields) {
                  line(indent + 3, "field vis=" +
                                       visibilityText(field.visibility) +
                                       " name=" + field.name.name + " " +
                                       spanText(field.span));
                  docs(indent + 4, field.docs);
                  type(indent + 4, *field.type, "type");
                }
              }
            },
            [&](const InterfaceDecl &decl) {
              interfaceDecl(indent + 1, decl, "declaration");
            },
            [&](const ImplDecl &decl) {
              implDecl(indent + 1, decl, "declaration");
            },
            [&](const TypeAliasDecl &decl) {
              line(indent + 1, "TypeAlias vis=" +
                                   visibilityText(decl.visibility) +
                                   " name=" + decl.name.name + " " +
                                   spanText(decl.span));
              for (const auto &generic : decl.generics)
                genericParameter(indent + 2, generic, "generic");
              type(indent + 2, *decl.type, "type");
            },
            [&](const ConstantDecl &decl) {
              constantDecl(indent + 1, decl, "declaration");
            },
            [&](const StaticDecl &decl) {
              line(indent + 1, "Static vis=" +
                                   visibilityText(decl.visibility) +
                                   " name=" + decl.name.name + " " +
                                   spanText(decl.span));
              type(indent + 2, *decl.type, "type");
              expr(indent + 2, *decl.value, "value");
            },
            [&](const ForeignDecl &decl) {
              line(indent + 1, "Foreign vis=" +
                                   visibilityText(decl.visibility) +
                                   " symbol=\"" +
                                   escapeText(decl.symbol) + "\" " +
                                   spanText(decl.span));
              signature(indent + 2, decl.signature);
            },
            [&](const CompositionDecl &decl) {
              line(indent + 1, "Composition name=" + decl.name.name + " " +
                                   spanText(decl.span));
              annotations(indent + 2, decl.annotations);
            },
            [&](const ExampleDecl &decl) {
              line(indent + 1, "Example name=" + decl.name.name + " " +
                                   spanText(decl.span));
              if (decl.body)
                block(indent + 2, *decl.body, "body");
            },
        },
        entry.declaration);
  }

  void useDecl(int indent, const UseDecl &use) {
    line(indent, "Use path=" + pathText(use.path) + " group=" +
                     (use.hasGroup ? "[" + pathText(use.group) + "]"
                                   : std::string("none")) +
                     " " + spanText(use.span));
  }
};

} // namespace

bool SourceSpan::valid() const { return begin.offset <= end.offset; }

std::string_view syntaxDiagnosticCodeName(SyntaxDiagnosticCode code) {
  switch (code) {
  case SyntaxDiagnosticCode::IllegalSymbol:
    return "E0001";
  case SyntaxDiagnosticCode::Unclosed:
    return "E0002";
  case SyntaxDiagnosticCode::MissingSymbol:
    return "E0003";
  case SyntaxDiagnosticCode::SyntaxNotAllowed:
    return "E0004";
  }
  return "E0004";
}

std::string dumpSourceAst(const SourceFile &file) {
  AstDumper dumper;
  return dumper.run(file);
}

std::string
dumpSyntaxDiagnostics(const std::vector<SyntaxDiagnostic> &diagnostics) {
  std::ostringstream out;
  for (const auto &diagnostic : diagnostics) {
    out << syntaxDiagnosticCodeName(diagnostic.code) << " @"
        << diagnostic.span.begin.line << ":"
        << diagnostic.span.begin.column << "-"
        << diagnostic.span.end.line << ":"
        << diagnostic.span.end.column << " bytes=["
        << diagnostic.span.begin.offset << ","
        << diagnostic.span.end.offset << ") " << diagnostic.message << "\n";
  }
  return out.str();
}

} // namespace zeno::stage0::frontend
