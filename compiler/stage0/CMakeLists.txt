# Build the reusable compiler components once.
find_package(Threads REQUIRED)
add_library(zeno-stage0-core STATIC
  src/c_bindgen.cpp
  src/c_bridge.cpp
  src/ctfe.cpp
  src/effect_check.cpp
  src/fact_check.cpp
  src/hir_decl_lowering.cpp
  src/hir_expr_lowering.cpp
  src/hir_pattern_lowering.cpp
  src/hir_semantics.cpp
  src/incremental_cache.cpp
  src/lexer.cpp
  src/llvm_lowering.cpp
  src/manifest.cpp
  src/parser.cpp
  src/mir_cfg_lowering.cpp
  src/mir_value_lowering.cpp
  src/monomorphization.cpp
  src/ownership_check.cpp
  src/package_ctfe.cpp
  src/package_graph.cpp
  src/package_semantic_input.cpp
  src/package_type_materialization.cpp
  src/parallel_scheduler.cpp
  src/runtime_symbol_registry.cpp
  src/runtime_call_lowering.cpp
  src/semantic_driver.cpp
  src/semantic_ir.cpp
  src/semantic_pipeline.cpp
  src/source_ast.cpp
  src/type_check.cpp
  src/typed_ast.cpp
)
target_compile_features(zeno-stage0-core PUBLIC cxx_std_20)
target_link_libraries(zeno-stage0-core PUBLIC Threads::Threads)

add_executable(zeno src/cli_main.cpp)
target_compile_features(zeno PRIVATE cxx_std_20)
target_link_libraries(zeno PRIVATE zeno-stage0-core)

if(BUILD_TESTING)
  set(zeno_llvm_hints "$ENV{LLVM_TOOLS_BINARY_DIR}")
  foreach(llvm_dir IN ITEMS "${LLVM_DIR}" "$ENV{LLVM_DIR}")
    if(llvm_dir)
      list(APPEND zeno_llvm_hints "${llvm_dir}/../../../bin")
    endif()
  endforeach()
  find_program(ZENO_LLVM_CLANG NAMES clang-21 clang
    HINTS ${zeno_llvm_hints} /opt/homebrew/opt/llvm@21/bin /usr/local/opt/llvm@21/bin
    REQUIRED)
  target_compile_definitions(zeno-stage0-core PRIVATE ZENO_LLVM_CLANG="${ZENO_LLVM_CLANG}")
  target_compile_definitions(zeno PRIVATE ZENO_LLVM_CLANG="${ZENO_LLVM_CLANG}")

  function(zeno_component_test component)
    string(REPLACE "_" "-" name "${component}")
    add_executable(zeno-${name}-test tests/${component}_test.cpp)
    target_link_libraries(zeno-${name}-test PRIVATE zeno-stage0-core)
    add_test(NAME zeno-${name} COMMAND zeno-${name}-test)
  endfunction()

  foreach(component IN ITEMS
      typed_ast semantic_ir hir_expr_lowering hir_decl_lowering hir_pattern_lowering
      mir_cfg_lowering semantic_pipeline ownership_check ctfe type_check
      llvm_lowering incremental_cache monomorphization semantic_driver
      package_semantic_input package_type_materialization package_ctfe
      parallel_scheduler effect_check fact_check c_bindgen c_bridge
      runtime_symbol_registry runtime_call_lowering manifest package_graph
      frontend)
    zeno_component_test(${component})
  endforeach()

  target_compile_definitions(zeno-frontend-test PRIVATE
    ZENO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

  foreach(component IN ITEMS c-bindgen runtime-call-lowering)
    target_compile_definitions(zeno-${component}-test PRIVATE ZENO_LLVM_CLANG="${ZENO_LLVM_CLANG}")
  endforeach()
  set_tests_properties(zeno-c-bridge zeno-llvm-lowering PROPERTIES
    ENVIRONMENT "ZENO_LLVM_CLANG=${ZENO_LLVM_CLANG}")

  add_executable(zeno-cli-spec-test tests/cli_spec_test.cpp)
  target_compile_features(zeno-cli-spec-test PRIVATE cxx_std_20)
  add_dependencies(zeno-cli-spec-test zeno)
  add_test(NAME zeno-cli-spec
    COMMAND zeno-cli-spec-test $<TARGET_FILE:zeno> "${CMAKE_SOURCE_DIR}")
endif()
