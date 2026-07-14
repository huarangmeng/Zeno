add_executable(zeno-stage0
  src/c_bindgen.cpp
  src/c_bridge.cpp
  src/ctfe.cpp
  src/effect_check.cpp
  src/hir_decl_lowering.cpp
  src/hir_expr_lowering.cpp
  src/hir_pattern_lowering.cpp
  src/incremental_cache.cpp
  src/llvm_lowering.cpp
  src/main.cpp
  src/mir_cfg_lowering.cpp
  src/mir_value_lowering.cpp
  src/monomorphization.cpp
  src/ownership_check.cpp
  src/package_ctfe.cpp
  src/package_semantic_input.cpp
  src/package_type_materialization.cpp
  src/parallel_scheduler.cpp
  src/runtime_symbol_registry.cpp
  src/runtime_call_lowering.cpp
  src/semantic_ir.cpp
  src/semantic_driver.cpp
  src/semantic_pipeline.cpp
  src/structured_mir.cpp
  src/structured_semantic_adapter.cpp
  src/type_check.cpp
  src/typed_ast.cpp
)

set_target_properties(zeno-stage0 PROPERTIES OUTPUT_NAME zeno)

target_compile_features(zeno-stage0 PRIVATE cxx_std_20)

find_package(LLVM REQUIRED CONFIG)
find_package(Threads REQUIRED)
if(NOT LLVM_PACKAGE_VERSION MATCHES "^21\\.")
  message(FATAL_ERROR "Zeno stage0 requires LLVM 21.x, found ${LLVM_PACKAGE_VERSION}")
endif()

find_program(ZENO_LLVM_CLANG
  NAMES clang
  HINTS "${LLVM_TOOLS_BINARY_DIR}"
  NO_DEFAULT_PATH
)
if(NOT ZENO_LLVM_CLANG)
  message(FATAL_ERROR "Zeno stage0 requires clang from LLVM 21 tools; LLVM_TOOLS_BINARY_DIR=${LLVM_TOOLS_BINARY_DIR}")
endif()

find_program(ZENO_LLVM_AR
  NAMES llvm-ar
  HINTS "${LLVM_TOOLS_BINARY_DIR}"
  NO_DEFAULT_PATH
)
if(NOT ZENO_LLVM_AR)
  message(FATAL_ERROR "Zeno stage0 requires llvm-ar from LLVM 21 tools; LLVM_TOOLS_BINARY_DIR=${LLVM_TOOLS_BINARY_DIR}")
endif()

find_program(ZENO_LLVM_CLANGXX
  NAMES clang++
  HINTS "${LLVM_TOOLS_BINARY_DIR}"
  NO_DEFAULT_PATH
)
if(NOT ZENO_LLVM_CLANGXX)
  message(FATAL_ERROR "Zeno stage0 requires clang++ from LLVM 21 tools; LLVM_TOOLS_BINARY_DIR=${LLVM_TOOLS_BINARY_DIR}")
endif()

find_program(ZENO_LLVM_NM
  NAMES llvm-nm
  HINTS "${LLVM_TOOLS_BINARY_DIR}"
  NO_DEFAULT_PATH
)
if(NOT ZENO_LLVM_NM)
  message(FATAL_ERROR "Zeno stage0 requires llvm-nm from LLVM 21 tools; LLVM_TOOLS_BINARY_DIR=${LLVM_TOOLS_BINARY_DIR}")
endif()

message(STATUS "Found LLVM ${LLVM_PACKAGE_VERSION}")
message(STATUS "Using LLVM clang ${ZENO_LLVM_CLANG}")
message(STATUS "Using LLVM clang++ ${ZENO_LLVM_CLANGXX}")
message(STATUS "Using LLVM ar ${ZENO_LLVM_AR}")
message(STATUS "Using LLVM nm ${ZENO_LLVM_NM}")

target_compile_definitions(zeno-stage0 PRIVATE
  ZENO_LLVM_VERSION="${LLVM_PACKAGE_VERSION}"
  ZENO_NATIVE_CLANG="${ZENO_LLVM_CLANG}"
  ZENO_NATIVE_CLANGXX="${ZENO_LLVM_CLANGXX}"
  ZENO_NATIVE_AR="${ZENO_LLVM_AR}"
  ZENO_NATIVE_NM="${ZENO_LLVM_NM}"
  ZENO_STAGE0_RUNTIME_SOURCE_DIR="${PROJECT_SOURCE_DIR}/runtime/stage0"
)
target_link_libraries(zeno-stage0 PRIVATE Threads::Threads)

if(BUILD_TESTING)
  add_executable(zeno-structured-mir-test
    tests/structured_mir_test.cpp
    src/structured_mir.cpp
    src/typed_ast.cpp
  )
  target_compile_features(zeno-structured-mir-test PRIVATE cxx_std_20)
  add_test(NAME zeno-structured-mir COMMAND zeno-structured-mir-test)

  add_executable(zeno-typed-ast-test
    tests/typed_ast_test.cpp
    src/typed_ast.cpp
  )
  target_compile_features(zeno-typed-ast-test PRIVATE cxx_std_20)
  add_test(NAME zeno-typed-ast COMMAND zeno-typed-ast-test)

  add_executable(zeno-semantic-ir-test
    tests/semantic_ir_test.cpp
    src/semantic_ir.cpp
  )
  target_compile_features(zeno-semantic-ir-test PRIVATE cxx_std_20)
  add_test(NAME zeno-semantic-ir COMMAND zeno-semantic-ir-test)

  add_executable(zeno-hir-expr-lowering-test
    tests/hir_expr_lowering_test.cpp
    src/hir_expr_lowering.cpp
    src/mir_value_lowering.cpp
    src/semantic_ir.cpp
    src/typed_ast.cpp
  )
  target_compile_features(zeno-hir-expr-lowering-test PRIVATE cxx_std_20)
  add_test(NAME zeno-hir-expr-lowering COMMAND zeno-hir-expr-lowering-test)

  add_executable(zeno-hir-decl-lowering-test
    tests/hir_decl_lowering_test.cpp
    src/hir_decl_lowering.cpp
    src/semantic_ir.cpp
    src/typed_ast.cpp
  )
  target_compile_features(zeno-hir-decl-lowering-test PRIVATE cxx_std_20)
  add_test(NAME zeno-hir-decl-lowering COMMAND zeno-hir-decl-lowering-test)

  add_executable(zeno-hir-pattern-lowering-test
    tests/hir_pattern_lowering_test.cpp
    src/hir_pattern_lowering.cpp
    src/semantic_ir.cpp
    src/typed_ast.cpp
  )
  target_compile_features(zeno-hir-pattern-lowering-test PRIVATE cxx_std_20)
  add_test(NAME zeno-hir-pattern-lowering COMMAND zeno-hir-pattern-lowering-test)

  add_executable(zeno-mir-cfg-lowering-test
    tests/mir_cfg_lowering_test.cpp
    src/mir_cfg_lowering.cpp
    src/mir_value_lowering.cpp
    src/semantic_ir.cpp
  )
  target_compile_features(zeno-mir-cfg-lowering-test PRIVATE cxx_std_20)
  add_test(NAME zeno-mir-cfg-lowering COMMAND zeno-mir-cfg-lowering-test)

  add_executable(zeno-semantic-pipeline-test
    tests/semantic_pipeline_test.cpp
    src/hir_decl_lowering.cpp
    src/hir_expr_lowering.cpp
    src/mir_value_lowering.cpp
    src/semantic_ir.cpp
    src/semantic_pipeline.cpp
    src/typed_ast.cpp
  )
  target_compile_features(zeno-semantic-pipeline-test PRIVATE cxx_std_20)
  add_test(NAME zeno-semantic-pipeline COMMAND zeno-semantic-pipeline-test)

  add_executable(zeno-ownership-check-test
    tests/ownership_check_test.cpp
    src/ownership_check.cpp
  )
  target_compile_features(zeno-ownership-check-test PRIVATE cxx_std_20)
  add_test(NAME zeno-ownership-check COMMAND zeno-ownership-check-test)

  add_executable(zeno-ctfe-test
    tests/ctfe_test.cpp
    src/ctfe.cpp
  )
  target_compile_features(zeno-ctfe-test PRIVATE cxx_std_20)
  add_test(NAME zeno-ctfe COMMAND zeno-ctfe-test)

  add_executable(zeno-type-check-test
    tests/type_check_test.cpp
    src/type_check.cpp
  )
  target_compile_features(zeno-type-check-test PRIVATE cxx_std_20)
  add_test(NAME zeno-type-check COMMAND zeno-type-check-test)

  add_executable(zeno-llvm-lowering-test
    tests/llvm_lowering_test.cpp
    src/llvm_lowering.cpp
    src/semantic_ir.cpp
  )
  target_compile_features(zeno-llvm-lowering-test PRIVATE cxx_std_20)
  add_test(NAME zeno-llvm-lowering COMMAND zeno-llvm-lowering-test)

  add_executable(zeno-incremental-cache-test
    tests/incremental_cache_test.cpp
    src/incremental_cache.cpp
  )
  target_compile_features(zeno-incremental-cache-test PRIVATE cxx_std_20)
  add_test(NAME zeno-incremental-cache COMMAND zeno-incremental-cache-test)

  add_executable(zeno-monomorphization-test
    tests/monomorphization_test.cpp
    src/monomorphization.cpp
    src/semantic_ir.cpp
  )
  target_compile_features(zeno-monomorphization-test PRIVATE cxx_std_20)
  add_test(NAME zeno-monomorphization COMMAND zeno-monomorphization-test)

  add_executable(zeno-semantic-driver-test
    tests/semantic_driver_test.cpp
    src/ctfe.cpp
    src/effect_check.cpp
    src/hir_decl_lowering.cpp
    src/hir_expr_lowering.cpp
    src/llvm_lowering.cpp
    src/mir_value_lowering.cpp
    src/ownership_check.cpp
    src/package_ctfe.cpp
    src/runtime_call_lowering.cpp
    src/runtime_symbol_registry.cpp
    src/semantic_driver.cpp
    src/semantic_ir.cpp
    src/semantic_pipeline.cpp
    src/type_check.cpp
    src/typed_ast.cpp
  )
  target_compile_features(zeno-semantic-driver-test PRIVATE cxx_std_20)
  add_test(NAME zeno-semantic-driver COMMAND zeno-semantic-driver-test)

  add_executable(zeno-package-semantic-input-test
    tests/package_semantic_input_test.cpp
    src/ctfe.cpp
    src/effect_check.cpp
    src/hir_decl_lowering.cpp
    src/hir_expr_lowering.cpp
    src/llvm_lowering.cpp
    src/mir_cfg_lowering.cpp
    src/mir_value_lowering.cpp
    src/monomorphization.cpp
    src/ownership_check.cpp
    src/package_semantic_input.cpp
    src/package_ctfe.cpp
    src/package_type_materialization.cpp
    src/runtime_call_lowering.cpp
    src/runtime_symbol_registry.cpp
    src/semantic_driver.cpp
    src/semantic_ir.cpp
    src/semantic_pipeline.cpp
    src/type_check.cpp
    src/typed_ast.cpp
  )
  target_compile_features(zeno-package-semantic-input-test PRIVATE cxx_std_20)
  add_test(NAME zeno-package-semantic-input
    COMMAND zeno-package-semantic-input-test)

  add_executable(zeno-package-type-materialization-test
    tests/package_type_materialization_test.cpp
    src/package_type_materialization.cpp
    src/typed_ast.cpp
  )
  target_compile_features(zeno-package-type-materialization-test PRIVATE cxx_std_20)
  add_test(NAME zeno-package-type-materialization
    COMMAND zeno-package-type-materialization-test)

  add_executable(zeno-package-ctfe-test
    tests/package_ctfe_test.cpp
    src/ctfe.cpp
    src/package_ctfe.cpp
    src/semantic_ir.cpp
  )
  target_compile_features(zeno-package-ctfe-test PRIVATE cxx_std_20)
  add_test(NAME zeno-package-ctfe COMMAND zeno-package-ctfe-test)

  add_executable(zeno-structured-semantic-adapter-test
    tests/structured_semantic_adapter_test.cpp
    src/llvm_lowering.cpp
    src/semantic_ir.cpp
    src/structured_semantic_adapter.cpp
  )
  target_compile_features(zeno-structured-semantic-adapter-test PRIVATE cxx_std_20)
  target_compile_definitions(zeno-structured-semantic-adapter-test PRIVATE
    ZENO_LLVM_CLANG="${ZENO_LLVM_CLANG}"
  )
  add_test(NAME zeno-structured-semantic-adapter
    COMMAND zeno-structured-semantic-adapter-test)

  add_executable(zeno-parallel-scheduler-test
    tests/parallel_scheduler_test.cpp
    src/parallel_scheduler.cpp
  )
  target_compile_features(zeno-parallel-scheduler-test PRIVATE cxx_std_20)
  target_link_libraries(zeno-parallel-scheduler-test PRIVATE Threads::Threads)
  add_test(NAME zeno-parallel-scheduler COMMAND zeno-parallel-scheduler-test)

  add_executable(zeno-effect-check-test
    tests/effect_check_test.cpp
    src/effect_check.cpp
  )
  target_compile_features(zeno-effect-check-test PRIVATE cxx_std_20)
  add_test(NAME zeno-effect-check COMMAND zeno-effect-check-test)

  add_executable(zeno-c-bindgen-test
    tests/c_bindgen_test.cpp
    src/c_bindgen.cpp
  )
  target_compile_features(zeno-c-bindgen-test PRIVATE cxx_std_20)
  target_compile_definitions(zeno-c-bindgen-test PRIVATE
    ZENO_LLVM_CLANG="${ZENO_LLVM_CLANG}"
  )
  add_test(NAME zeno-c-bindgen COMMAND zeno-c-bindgen-test)

  add_test(NAME zeno-c-bindgen-cli
    COMMAND zeno-stage0 bindgen c
      --header ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/bindgen_cli.h
      --module fixture
  )
  set_tests_properties(zeno-c-bindgen-cli PROPERTIES
    PASS_REGULAR_EXPRESSION "module fixture.raw;"
  )

  add_executable(zeno-c-bridge-test
    tests/c_bridge_test.cpp
    src/c_bridge.cpp
  )
  target_compile_features(zeno-c-bridge-test PRIVATE cxx_std_20)
  add_test(NAME zeno-c-bridge COMMAND zeno-c-bridge-test)
  set_tests_properties(zeno-c-bridge PROPERTIES
    ENVIRONMENT "ZENO_LLVM_CLANG=${ZENO_LLVM_CLANG}"
  )

  add_executable(zeno-runtime-symbol-registry-test
    tests/runtime_symbol_registry_test.cpp
    src/runtime_symbol_registry.cpp
  )
  target_compile_features(zeno-runtime-symbol-registry-test PRIVATE cxx_std_20)
  add_test(NAME zeno-runtime-symbol-registry
    COMMAND zeno-runtime-symbol-registry-test)

  add_executable(zeno-runtime-call-lowering-test
    tests/runtime_call_lowering_test.cpp
    src/llvm_lowering.cpp
    src/runtime_call_lowering.cpp
    src/runtime_symbol_registry.cpp
    src/semantic_ir.cpp
  )
  target_compile_features(zeno-runtime-call-lowering-test PRIVATE cxx_std_20)
  target_compile_definitions(zeno-runtime-call-lowering-test PRIVATE
    ZENO_LLVM_CLANG="${ZENO_LLVM_CLANG}"
  )
  add_test(NAME zeno-runtime-call-lowering
    COMMAND zeno-runtime-call-lowering-test)
endif()
