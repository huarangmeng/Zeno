#pragma once

#include "ctfe.h"

#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace zeno::stage0::semantic {

enum class PackageCtfeValueKind : std::uint8_t { Const, Static };

enum class PackageCtfeInvocationKind : std::uint8_t {
  Function,
  DirectMethod,
  StaticMethod,
  MonomorphizedFunction,
};

enum class PackageCtfeStaticLifetime : std::uint8_t {
  Trivial,
  RegistersExitDestructor,
};

enum class PackageCtfeRuntimeCapability : std::uint8_t {
  RuntimeIo,
  Allocator,
  Thread,
  Task,
};

struct PackageCtfeFunctionPolicy {
  HirFunctionId function;
  std::vector<PackageCtfeRuntimeCapability> runtimeCapabilities;

  auto operator<=>(const PackageCtfeFunctionPolicy &) const = default;
};

struct PackageCtfeValueRequest {
  std::string id;
  SourceSpan span;
  PackageCtfeValueKind kind = PackageCtfeValueKind::Const;
  PackageCtfeInvocationKind invocation =
      PackageCtfeInvocationKind::Function;
  HirFunctionId function;
  std::vector<CtfeValue> arguments;
  PackageCtfeStaticLifetime staticLifetime =
      PackageCtfeStaticLifetime::Trivial;

  bool operator==(const PackageCtfeValueRequest &) const = default;
};

struct PackageCtfeLayoutRequest {
  std::string id;
  SourceSpan span;
  HirTypeId type;

  auto operator<=>(const PackageCtfeLayoutRequest &) const = default;
};

struct PackageCtfePlan {
  std::vector<PackageCtfeValueRequest> values;
  std::vector<PackageCtfeLayoutRequest> layouts;
  std::vector<PackageCtfeFunctionPolicy> functionPolicies;
};

struct PackageCtfeTargetLayout {
  std::uint64_t pointerSize = 8;
  std::uint64_t pointerAlignment = 8;
  std::uint64_t enumDiscriminantSize = 4;
  std::uint64_t enumDiscriminantAlignment = 4;
  std::uint64_t stringWordCount = 3;

  auto operator<=>(const PackageCtfeTargetLayout &) const = default;
};

struct PackageCtfeOptions {
  CtfeOptions interpreter;
  PackageCtfeTargetLayout target;

  auto operator<=>(const PackageCtfeOptions &) const = default;
};

struct PackageCtfeLayout {
  std::uint64_t size = 0;
  std::uint64_t alignment = 1;
  std::vector<std::uint64_t> fieldOffsets;

  auto operator<=>(const PackageCtfeLayout &) const = default;
};

using PackageCtfeMaterializedPayload =
    std::variant<CtfeValue, PackageCtfeLayout>;

struct PackageCtfeMaterialized {
  std::string id;
  PackageCtfeMaterializedPayload payload;

  bool operator==(const PackageCtfeMaterialized &) const = default;
};

enum class PackageCtfeDiagnosticCode : std::uint8_t {
  InvalidSemanticIr,
  InvalidRequest,
  DuplicateRequest,
  InvalidFunctionPolicy,
  MissingConstAnnotation,
  MissingFunction,
  NonMonomorphizedFunction,
  ForbiddenRuntimeIo,
  ForbiddenFfi,
  ForbiddenAllocator,
  ForbiddenThread,
  ForbiddenTask,
  ForbiddenExitDestructorInitialization,
  EvaluationFailed,
  MissingType,
  UnsupportedLayout,
  RecursiveLayout,
  LayoutOverflow,
};

struct PackageCtfeDiagnostic {
  PackageCtfeDiagnosticCode code =
      PackageCtfeDiagnosticCode::InvalidRequest;
  std::string requestId;
  SourceSpan span;
  std::string message;
  std::vector<HirFunctionId> callPath;
  std::optional<CtfeDiagnosticCode> interpreterCode;

  auto operator<=>(const PackageCtfeDiagnostic &) const = default;
};

struct PackageCtfeResult {
  std::vector<PackageCtfeMaterialized> materialized;
  std::vector<PackageCtfeDiagnostic> diagnostics;

  [[nodiscard]] bool accepted() const { return diagnostics.empty(); }
};

// The input module must be the verified, monomorphized semantic module emitted
// by SemanticDriver. This entry point verifies that contract again and fails
// closed before evaluating any request.
[[nodiscard]] PackageCtfeResult
materializePackageCtfe(const SemanticIrModule &module,
                       const PackageCtfePlan &plan,
                       PackageCtfeOptions options = {});

} // namespace zeno::stage0::semantic
