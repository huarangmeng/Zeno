#include "structured_mir.h"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <system_error>
#include <type_traits>

namespace zeno::stage0 {
namespace {

bool hasPrefix(std::string_view value, std::string_view prefix) {
  return value.size() >= prefix.size() &&
         value.substr(0, prefix.size()) == prefix;
}

bool isSimpleIdentifier(std::string_view value) {
  if (value.empty())
    return false;
  const auto isAlpha = [](unsigned char character) {
    return std::isalpha(character) != 0 || character == '_';
  };
  const auto isAlphaNumeric = [&](unsigned char character) {
    return isAlpha(character) || std::isdigit(character) != 0;
  };
  if (!isAlpha(static_cast<unsigned char>(value.front())))
    return false;
  return std::all_of(value.begin() + 1, value.end(), [&](char character) {
    return isAlphaNumeric(static_cast<unsigned char>(character));
  });
}

std::optional<std::int32_t> parseI32(std::string_view text) {
  if (text.empty() || text.front() == '+')
    return std::nullopt;
  std::size_t firstDigit = text.front() == '-' ? 1 : 0;
  if (firstDigit == text.size())
    return std::nullopt;
  if (!std::all_of(text.begin() + static_cast<std::ptrdiff_t>(firstDigit),
                   text.end(), [](char character) {
                     return character >= '0' && character <= '9';
                   })) {
    return std::nullopt;
  }

  std::int64_t value = 0;
  const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
  if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() ||
      value < std::numeric_limits<std::int32_t>::min() ||
      value > std::numeric_limits<std::int32_t>::max()) {
    return std::nullopt;
  }
  return static_cast<std::int32_t>(value);
}

std::optional<std::size_t> argumentIndex(std::string_view role) {
  if (!hasPrefix(role, "arg") || role.size() == 3)
    return std::nullopt;
  const std::string_view number = role.substr(3);
  if (number.size() > 1 && number.front() == '0')
    return std::nullopt;
  if (!std::all_of(number.begin(), number.end(), [](char character) {
        return character >= '0' && character <= '9';
      })) {
    return std::nullopt;
  }
  std::size_t index = 0;
  const auto parsed =
      std::from_chars(number.data(), number.data() + number.size(), index);
  if (parsed.ec != std::errc{} || parsed.ptr != number.data() + number.size())
    return std::nullopt;
  return index;
}

std::string operandText(const StructuredMirOperand &operand) {
  return std::visit(
      [](const auto &value) -> std::string {
        using Value = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<Value, StructuredMirI32Constant>) {
          return std::to_string(value.value);
        } else if constexpr (std::is_same_v<Value, StructuredMirParameter>) {
          return "%" + value.name;
        } else if constexpr (std::is_same_v<Value, StructuredMirTemporary>) {
          return "%t" + std::to_string(value.index);
        } else {
          return "%" + value.name + "#" + std::to_string(value.index);
        }
      },
      operand);
}

std::string binaryName(StructuredMirBinaryOperator operation) {
  switch (operation) {
  case StructuredMirBinaryOperator::Add:
    return "add";
  case StructuredMirBinaryOperator::Subtract:
    return "sub";
  case StructuredMirBinaryOperator::Multiply:
    return "mul";
  case StructuredMirBinaryOperator::SignedDivide:
    return "sdiv";
  }
  return "add";
}

std::string compoundAssignmentSymbol(StructuredMirBinaryOperator operation) {
  switch (operation) {
  case StructuredMirBinaryOperator::Add:
    return "+=";
  case StructuredMirBinaryOperator::Subtract:
    return "-=";
  case StructuredMirBinaryOperator::Multiply:
    return "*=";
  case StructuredMirBinaryOperator::SignedDivide:
    return "/=";
  }
  return "+=";
}

struct OwnerGraph {
  std::map<std::string, std::vector<const ExpressionNode *>> nodes;
  std::map<std::string, std::vector<const ExpressionEdge *>> edges;
};

OwnerGraph selectOwnerGraph(const ExpressionGraph &graph,
                            std::string_view owner) {
  OwnerGraph selected;
  for (const auto &node : graph.nodes) {
    if (node.origin.owner == owner)
      selected.nodes[node.id.value].push_back(&node);
  }
  for (const auto &edge : graph.edges) {
    if (edge.origin.owner == owner)
      selected.edges[edge.parent.value].push_back(&edge);
  }
  return selected;
}

class FunctionLowerer {
public:
  FunctionLowerer(const StructuredMirFunctionInput &input,
                  const OwnerGraph &graph)
      : input_(input), graph_(graph), parameters_(input.parameters.begin(),
                                                 input.parameters.end()) {}

  std::optional<StructuredMirFunction> lower() {
    if (!isSimpleIdentifier(input_.name)) {
      fail("function name is not a simple LLVM identifier");
      return std::nullopt;
    }
    if (input_.returnType != "I32") {
      fail("return type is not I32");
      return std::nullopt;
    }
    if (input_.root.value.empty()) {
      fail("root expression ID is empty");
      return std::nullopt;
    }
    std::set<std::string> seenParameters;
    for (const auto &parameter : input_.parameters) {
      if (!isSimpleIdentifier(parameter)) {
        fail("parameter '" + parameter +
             "' is not a simple LLVM identifier");
        return std::nullopt;
      }
      if (!seenParameters.insert(parameter).second) {
        fail("duplicate parameter '" + parameter + "'");
        return std::nullopt;
      }
    }

    for (const auto &statement : input_.body) {
      if (!lowerBodyStatement(statement))
        return std::nullopt;
    }

    const auto result = lowerExpression(input_.root.value);
    if (!result)
      return std::nullopt;

    StructuredMirFunction function;
    function.name = input_.name;
    function.returnType = StructuredMirType::I32;
    for (const auto &parameter : input_.parameters)
      function.parameters.push_back({parameter});
    function.blocks.push_back(StructuredMirBasicBlock{
        "bb0", std::move(statements_), StructuredMirReturn{*result},
        std::move(instructions_)});
    return function;
  }

  const std::string &reason() const { return reason_; }

private:
  const ExpressionNode *uniqueNode(std::string_view id) {
    const auto found = graph_.nodes.find(std::string(id));
    if (found == graph_.nodes.end()) {
      fail("missing expression '" + std::string(id) + "'");
      return nullptr;
    }
    if (found->second.size() != 1) {
      fail("ambiguous expression '" + std::string(id) + "'");
      return nullptr;
    }
    return found->second.front();
  }

  std::vector<const ExpressionEdge *> expressionEdges(std::string_view id) {
    const auto found = graph_.edges.find(std::string(id));
    if (found == graph_.edges.end())
      return {};
    return found->second;
  }

  std::optional<std::string>
  childForRole(std::string_view parent,
               const std::vector<const ExpressionEdge *> &edges,
               std::string_view role) {
    const ExpressionEdge *selected = nullptr;
    for (const auto *edge : edges) {
      if (edge->role != role)
        continue;
      if (selected != nullptr) {
        fail("expression '" + std::string(parent) + "' has duplicate '" +
             std::string(role) + "' edges");
        return std::nullopt;
      }
      selected = edge;
    }
    if (selected == nullptr) {
      fail("expression '" + std::string(parent) + "' is missing '" +
           std::string(role) + "' edge");
      return std::nullopt;
    }
    const auto *child = std::get_if<ExpressionId>(&selected->child);
    if (child == nullptr) {
      fail("expression '" + std::string(parent) + "' has non-expression '" +
           std::string(role) + "' edge");
      return std::nullopt;
    }
    return child->value;
  }

  bool validateRoles(std::string_view id,
                     const std::vector<const ExpressionEdge *> &edges,
                     const std::set<std::string> &roles) {
    for (const auto *edge : edges) {
      if (!roles.contains(edge->role)) {
        fail("expression '" + std::string(id) + "' has unsupported edge role '" +
             edge->role + "'");
        return false;
      }
    }
    return true;
  }

  std::optional<StructuredMirOperand> lowerExpression(const std::string &id) {
    if (const auto found = lowered_.find(id); found != lowered_.end())
      return StructuredMirOperand{found->second};
    if (!active_.insert(id).second) {
      fail("expression cycle at '" + id + "'");
      return std::nullopt;
    }

    const ExpressionNode *node = uniqueNode(id);
    if (node == nullptr) {
      active_.erase(id);
      return std::nullopt;
    }
    const auto edges = expressionEdges(id);
    if (hasPrefix(node->fact, "int-literal:")) {
      if (!edges.empty()) {
        fail("integer expression '" + id + "' has child edges");
      } else if (const auto parsed = parseI32(
                     std::string_view(node->fact).substr(12))) {
        active_.erase(id);
        return StructuredMirOperand{StructuredMirI32Constant{*parsed}};
      } else {
        fail("integer expression '" + id + "' is outside signed I32 decimal range");
      }
    } else if (hasPrefix(node->fact, "name:")) {
      const std::string name = node->fact.substr(5);
      if (!edges.empty()) {
        fail("name expression '" + id + "' has child edges");
      } else if (const auto local = locals_.find(name);
                 local != locals_.end()) {
        active_.erase(id);
        return StructuredMirOperand{local->second};
      } else if (!parameters_.contains(name)) {
        fail("name expression '" + id +
             "' is not an I32 parameter or local");
      } else {
        active_.erase(id);
        return StructuredMirOperand{StructuredMirParameter{name}};
      }
    } else {
      std::optional<StructuredMirRvalue> value;
      if (hasPrefix(node->fact, "binary:")) {
        value = lowerBinary(*node, edges);
      } else if (hasPrefix(node->fact, "call:")) {
        value = lowerCall(*node, edges);
      } else {
        fail("expression '" + id + "' has unsupported fact '" + node->fact + "'");
      }
      active_.erase(id);
      if (!value)
        return std::nullopt;
      const StructuredMirTemporary temporary{nextTemporary_++};
      StructuredMirStatement statement{temporary, std::move(*value)};
      statements_.push_back(statement);
      instructions_.push_back(std::move(statement));
      lowered_.insert({id, temporary});
      return StructuredMirOperand{temporary};
    }

    active_.erase(id);
    return std::nullopt;
  }

  std::optional<StructuredMirRvalue>
  lowerBinary(const ExpressionNode &node,
              const std::vector<const ExpressionEdge *> &edges) {
    StructuredMirBinaryOperator operation;
    if (node.fact == "binary:+")
      operation = StructuredMirBinaryOperator::Add;
    else if (node.fact == "binary:-")
      operation = StructuredMirBinaryOperator::Subtract;
    else if (node.fact == "binary:*")
      operation = StructuredMirBinaryOperator::Multiply;
    else if (node.fact == "binary:/")
      operation = StructuredMirBinaryOperator::SignedDivide;
    else {
      fail("expression '" + node.id.value + "' has unsupported binary operator");
      return std::nullopt;
    }
    if (!validateRoles(node.id.value, edges, {"left", "right"}))
      return std::nullopt;
    const auto leftId = childForRole(node.id.value, edges, "left");
    if (!leftId)
      return std::nullopt;
    const auto rightId = childForRole(node.id.value, edges, "right");
    if (!rightId)
      return std::nullopt;
    const auto left = lowerExpression(*leftId);
    if (!left)
      return std::nullopt;
    const auto right = lowerExpression(*rightId);
    if (!right)
      return std::nullopt;
    return StructuredMirBinary{operation, *left, *right};
  }

  bool validateCalleeEdge(const ExpressionNode &call,
                          const ExpressionEdge &edge,
                          std::string_view callee) {
    const auto *calleeId = std::get_if<ExpressionId>(&edge.child);
    if (calleeId == nullptr) {
      fail("call expression '" + call.id.value +
           "' has non-expression callee edge");
      return false;
    }
    const ExpressionNode *calleeNode = uniqueNode(calleeId->value);
    if (calleeNode == nullptr)
      return false;
    if (calleeNode->fact != "name:" + std::string(callee) ||
        !expressionEdges(calleeId->value).empty()) {
      fail("call expression '" + call.id.value +
           "' has inconsistent callee edge");
      return false;
    }
    return true;
  }

  std::optional<StructuredMirRvalue>
  lowerCall(const ExpressionNode &node,
            const std::vector<const ExpressionEdge *> &edges) {
    const std::string callee = node.fact.substr(5);
    if (!isSimpleIdentifier(callee)) {
      fail("call expression '" + node.id.value +
           "' target is not a simple LLVM identifier");
      return std::nullopt;
    }

    std::map<std::size_t, const ExpressionEdge *> arguments;
    const ExpressionEdge *calleeEdge = nullptr;
    for (const auto *edge : edges) {
      if (edge->role == "callee") {
        if (calleeEdge != nullptr) {
          fail("call expression '" + node.id.value +
               "' has duplicate callee edges");
          return std::nullopt;
        }
        calleeEdge = edge;
        continue;
      }
      const auto index = argumentIndex(edge->role);
      if (!index) {
        fail("call expression '" + node.id.value +
             "' has unsupported edge role '" + edge->role + "'");
        return std::nullopt;
      }
      if (!arguments.insert({*index, edge}).second) {
        fail("call expression '" + node.id.value + "' has duplicate 'arg" +
             std::to_string(*index) + "' edges");
        return std::nullopt;
      }
    }
    if (calleeEdge != nullptr && !validateCalleeEdge(node, *calleeEdge, callee))
      return std::nullopt;

    std::vector<StructuredMirOperand> loweredArguments;
    loweredArguments.reserve(arguments.size());
    for (std::size_t index = 0; index < arguments.size(); ++index) {
      const auto found = arguments.find(index);
      if (found == arguments.end()) {
        fail("call expression '" + node.id.value + "' is missing 'arg" +
             std::to_string(index) + "' edge");
        return std::nullopt;
      }
      const auto *argumentId = std::get_if<ExpressionId>(&found->second->child);
      if (argumentId == nullptr) {
        fail("call expression '" + node.id.value + "' has non-expression 'arg" +
             std::to_string(index) + "' edge");
        return std::nullopt;
      }
      const auto argument = lowerExpression(argumentId->value);
      if (!argument)
        return std::nullopt;
      loweredArguments.push_back(*argument);
    }
    return StructuredMirDirectCall{callee, std::move(loweredArguments)};
  }

  bool lowerBodyStatement(
      const StructuredMirBodyStatementInput &statement) {
    return std::visit(
        [&](const auto &input) {
          using Input = std::decay_t<decltype(input)>;
          if constexpr (std::is_same_v<
                            Input,
                            StructuredMirLocalBindingInput>) {
            return lowerLocalBinding(input);
          } else if constexpr (std::is_same_v<
                                   Input,
                                   StructuredMirAssignmentInput>) {
            return lowerAssignment(input);
          } else if constexpr (std::is_same_v<
                                   Input,
                                   StructuredMirCompoundAssignmentInput>) {
            return lowerCompoundAssignment(input);
          } else {
            const auto value = lowerExpression(input.expression.value);
            if (!value)
              return false;
            instructions_.push_back(StructuredMirEvaluate{*value});
            return true;
          }
        },
        statement);
  }

  bool lowerLocalBinding(
      const StructuredMirLocalBindingInput &binding) {
    if (!isSimpleIdentifier(binding.name)) {
      fail("local name '" + binding.name +
           "' is not a simple LLVM identifier");
      return false;
    }
    if (parameters_.contains(binding.name) || locals_.contains(binding.name)) {
      fail("duplicate local '" + binding.name + "'");
      return false;
    }
    const auto initializer = lowerExpression(binding.initializer.value);
    if (!initializer)
      return false;
    StructuredMirLocal local{nextLocal_++, binding.name, binding.isMutable};
    locals_.insert({binding.name, local});
    instructions_.push_back(
        StructuredMirLocalBinding{local, *initializer});
    return true;
  }

  const StructuredMirLocal *mutableLocal(std::string_view name) {
    const auto found = locals_.find(std::string(name));
    if (found == locals_.end()) {
      fail("assignment target '" + std::string(name) +
           "' is not an I32 local");
      return nullptr;
    }
    if (!found->second.isMutable) {
      fail("assignment target '" + std::string(name) + "' is immutable");
      return nullptr;
    }
    return &found->second;
  }

  bool lowerAssignment(const StructuredMirAssignmentInput &assignment) {
    const StructuredMirLocal *local = mutableLocal(assignment.name);
    if (local == nullptr)
      return false;
    const auto value = lowerExpression(assignment.value.value);
    if (!value)
      return false;
    instructions_.push_back(StructuredMirLocalAssignment{*local, *value});
    lowered_.clear();
    return true;
  }

  bool lowerCompoundAssignment(
      const StructuredMirCompoundAssignmentInput &assignment) {
    const StructuredMirLocal *local = mutableLocal(assignment.name);
    if (local == nullptr)
      return false;
    const auto value = lowerExpression(assignment.value.value);
    if (!value)
      return false;
    instructions_.push_back(StructuredMirLocalCompoundAssignment{
        *local, assignment.operation, *value});
    lowered_.clear();
    return true;
  }

  void fail(std::string reason) {
    if (reason_.empty())
      reason_ = std::move(reason);
  }

  const StructuredMirFunctionInput &input_;
  const OwnerGraph &graph_;
  std::set<std::string> parameters_;
  std::map<std::string, StructuredMirLocal> locals_;
  std::set<std::string> active_;
  std::map<std::string, StructuredMirTemporary> lowered_;
  std::vector<StructuredMirStatement> statements_;
  std::vector<StructuredMirInstruction> instructions_;
  std::size_t nextTemporary_ = 0;
  std::size_t nextLocal_ = 0;
  std::string reason_;
};

std::string mirRvalueText(const StructuredMirRvalue &rvalue) {
  return std::visit(
      [](const auto &value) -> std::string {
        using Value = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<Value, StructuredMirUse>) {
          return "use " + operandText(value.operand);
        } else if constexpr (std::is_same_v<Value, StructuredMirBinary>) {
          return binaryName(value.operation) + " " + operandText(value.left) +
                 ", " + operandText(value.right);
        } else {
          std::string text = "call @" + value.function + "(";
          for (std::size_t index = 0; index < value.arguments.size(); ++index) {
            if (index != 0)
              text += ", ";
            text += operandText(value.arguments[index]);
          }
          return text + ")";
        }
      },
      rvalue);
}

std::string mirInstructionText(const StructuredMirInstruction &instruction) {
  return std::visit(
      [](const auto &value) -> std::string {
        using Value = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<Value, StructuredMirStatement>) {
          return "%t" + std::to_string(value.destination.index) +
                 ": I32 = " + mirRvalueText(value.value);
        } else if constexpr (std::is_same_v<Value,
                                            StructuredMirLocalBinding>) {
          return "local " + operandText(value.local) + ": I32 " +
                 (value.local.isMutable ? "mutable" : "immutable") + " = " +
                 operandText(value.initializer);
        } else if constexpr (std::is_same_v<Value,
                                            StructuredMirLocalAssignment>) {
          return "assign " + operandText(value.local) + ": I32 = " +
                 operandText(value.value);
        } else if constexpr (
            std::is_same_v<Value, StructuredMirLocalCompoundAssignment>) {
          return "compound-assign " + operandText(value.local) + ": I32 " +
                 compoundAssignmentSymbol(value.operation) + " " +
                 operandText(value.value);
        } else {
          return "evaluate I32 " + operandText(value.value);
        }
      },
      instruction);
}

class LlvmRenderer {
public:
  explicit LlvmRenderer(const StructuredMirFunction &function)
      : function_(function) {}

  std::string render() {
    std::ostringstream output;
    output << "define i32 @" << function_.name << '(';
    for (std::size_t index = 0; index < function_.parameters.size(); ++index) {
      if (index != 0)
        output << ", ";
      output << "i32 %" << function_.parameters[index].name;
    }
    output << ") {\n";
    for (const auto &block : function_.blocks) {
      output << block.name << ":\n";
      if (!block.instructions.empty()) {
        renderLocalAllocations(output, block.instructions);
        for (const auto &instruction : block.instructions)
          renderInstruction(output, instruction);
      } else {
        for (const auto &statement : block.statements)
          renderStatement(output, statement);
      }
      const auto &terminator = std::get<StructuredMirReturn>(block.terminator);
      const std::string returnValue =
          materializeOperand(output, terminator.value);
      output << "  ret i32 " << returnValue << "\n";
    }
    output << "}\n";
    return output.str();
  }

private:
  std::string llvmOperand(const StructuredMirOperand &operand) const {
    if (const auto *temporary = std::get_if<StructuredMirTemporary>(&operand)) {
      const auto alias = aliases_.find(temporary->index);
      if (alias != aliases_.end())
        return llvmOperand(alias->second);
    }
    return operandText(operand);
  }

  std::string materializeOperand(std::ostringstream &output,
                                 const StructuredMirOperand &operand) {
    if (const auto *temporary = std::get_if<StructuredMirTemporary>(&operand)) {
      const auto alias = aliases_.find(temporary->index);
      if (alias != aliases_.end())
        return materializeOperand(output, alias->second);
    }
    if (const auto *local = std::get_if<StructuredMirLocal>(&operand)) {
      const std::string value = "%l" + std::to_string(local->index) +
                                ".load" + std::to_string(nextLocalValue_++);
      output << "  " << value << " = load i32, ptr %l" << local->index
             << "\n";
      return value;
    }
    return llvmOperand(operand);
  }

  void renderLocalAllocations(
      std::ostringstream &output,
      const std::vector<StructuredMirInstruction> &instructions) {
    for (const auto &instruction : instructions) {
      const auto *binding = std::get_if<StructuredMirLocalBinding>(&instruction);
      if (binding != nullptr)
        output << "  %l" << binding->local.index << " = alloca i32\n";
    }
  }

  void renderInstruction(std::ostringstream &output,
                         const StructuredMirInstruction &instruction) {
    std::visit(
        [&](const auto &value) {
          using Value = std::decay_t<decltype(value)>;
          if constexpr (std::is_same_v<Value, StructuredMirStatement>) {
            renderStatement(output, value);
          } else if constexpr (std::is_same_v<Value,
                                               StructuredMirLocalBinding>) {
            const std::string initializer =
                materializeOperand(output, value.initializer);
            output << "  store i32 " << initializer
                   << ", ptr %l" << value.local.index << "\n";
          } else if constexpr (std::is_same_v<
                                   Value, StructuredMirLocalAssignment>) {
            const std::string assigned =
                materializeOperand(output, value.value);
            output << "  store i32 " << assigned
                   << ", ptr %l" << value.local.index << "\n";
          } else if constexpr (std::is_same_v<
                                   Value,
                                   StructuredMirLocalCompoundAssignment>) {
            const std::string current =
                materializeOperand(output, StructuredMirOperand{value.local});
            const std::string right = materializeOperand(output, value.value);
            const std::string next = "%l" + std::to_string(value.local.index) +
                                     ".next" +
                                     std::to_string(nextLocalValue_++);
            output << "  " << next << " = " << binaryName(value.operation)
                   << " i32 " << current << ", " << right << "\n";
            output << "  store i32 " << next << ", ptr %l"
                   << value.local.index << "\n";
          } else {
            static_cast<void>(materializeOperand(output, value.value));
          }
        },
        instruction);
  }

  void renderStatement(std::ostringstream &output,
                       const StructuredMirStatement &statement) {
    if (const auto *use = std::get_if<StructuredMirUse>(&statement.value)) {
      aliases_[statement.destination.index] = use->operand;
      return;
    }
    if (const auto *binary = std::get_if<StructuredMirBinary>(&statement.value)) {
      const std::string left = materializeOperand(output, binary->left);
      const std::string right = materializeOperand(output, binary->right);
      output << "  %t" << statement.destination.index << " = "
             << binaryName(binary->operation) << " i32 " << left << ", "
             << right << "\n";
      return;
    }
    const auto &call = std::get<StructuredMirDirectCall>(statement.value);
    std::vector<std::string> arguments;
    arguments.reserve(call.arguments.size());
    for (const auto &argument : call.arguments)
      arguments.push_back(materializeOperand(output, argument));
    output << "  %t" << statement.destination.index << " = call i32 @"
           << call.function << '(';
    for (std::size_t index = 0; index < call.arguments.size(); ++index) {
      if (index != 0)
        output << ", ";
      output << "i32 " << arguments[index];
    }
    output << ")\n";
  }

  const StructuredMirFunction &function_;
  std::map<std::size_t, StructuredMirOperand> aliases_;
  std::size_t nextLocalValue_ = 0;
};

}

const StructuredMirBasicBlock *StructuredMirFunction::entryBlock() const {
  return blocks.empty() ? nullptr : &blocks.front();
}

StructuredMirBasicBlock *StructuredMirFunction::entryBlock() {
  return blocks.empty() ? nullptr : &blocks.front();
}

const StructuredMirFunction *
StructuredMirModule::findFunction(std::string_view name) const {
  const auto found = std::find_if(
      functions.begin(), functions.end(),
      [&](const StructuredMirFunction &function) { return function.name == name; });
  return found == functions.end() ? nullptr : &*found;
}

StructuredMirFunction *StructuredMirModule::findFunction(std::string_view name) {
  const auto found = std::find_if(
      functions.begin(), functions.end(),
      [&](const StructuredMirFunction &function) { return function.name == name; });
  return found == functions.end() ? nullptr : &*found;
}

bool StructuredMirLoweringResult::accepted() const {
  return unsupported.empty();
}

const StructuredMirUnsupportedFunction *
StructuredMirLoweringResult::findUnsupported(std::string_view name) const {
  const auto found = std::find_if(
      unsupported.begin(), unsupported.end(),
      [&](const StructuredMirUnsupportedFunction &entry) {
        return entry.name == name;
      });
  return found == unsupported.end() ? nullptr : &*found;
}

StructuredMirLoweringResult
lowerStructuredMir(const ExpressionGraph &graph,
                   const std::vector<StructuredMirFunctionInput> &functions) {
  StructuredMirLoweringResult result;
  std::set<std::string> seenFunctions;
  for (const auto &input : functions) {
    if (!seenFunctions.insert(input.name).second) {
      result.unsupported.push_back(
          {input.name, "duplicate function input '" + input.name + "'"});
      continue;
    }
    const OwnerGraph ownerGraph = selectOwnerGraph(graph, input.name);
    FunctionLowerer lowerer(input, ownerGraph);
    if (auto function = lowerer.lower()) {
      result.module.functions.push_back(std::move(*function));
    } else {
      result.unsupported.push_back({input.name, lowerer.reason()});
    }
  }
  return result;
}

std::vector<std::string>
renderStructuredMir(const StructuredMirModule &module) {
  std::vector<std::string> lines;
  for (const auto &function : module.functions) {
    std::string signature = "fn @" + function.name + "(";
    for (std::size_t index = 0; index < function.parameters.size(); ++index) {
      if (index != 0)
        signature += ", ";
      signature += "%" + function.parameters[index].name + ": I32";
    }
    lines.push_back(signature + ") -> I32 {");
    for (const auto &block : function.blocks) {
      lines.push_back("  " + block.name + ":");
      if (!block.instructions.empty()) {
        for (const auto &instruction : block.instructions)
          lines.push_back("    " + mirInstructionText(instruction));
      } else {
        for (const auto &statement : block.statements) {
          lines.push_back("    %t" +
                          std::to_string(statement.destination.index) +
                          ": I32 = " + mirRvalueText(statement.value));
        }
      }
      const auto &terminator = std::get<StructuredMirReturn>(block.terminator);
      lines.push_back("    return " + operandText(terminator.value));
    }
    lines.push_back("}");
  }
  return lines;
}

std::string
renderStructuredLlvmFunction(const StructuredMirFunction &function) {
  return LlvmRenderer(function).render();
}

}
