# Build the reusable compiler components once.
find_package(Threads REQUIRED)
add_library(zeno-stage0-core STATIC
  src/api_summary.cpp
  src/c_bindgen.cpp
  src/c_bridge.cpp
  src/ctfe.cpp
  src/effect_check.cpp
  src/fact_check.cpp
  src/hir_semantics.cpp
  src/incremental_cache.cpp
  src/lexer.cpp
  src/llvm_lowering.cpp
  src/manifest.cpp
  src/module_loader.cpp
  src/name_resolver.cpp
  src/parser.cpp
  src/mir_builder.cpp
  src/mir_cfg_lowering.cpp
  src/mir_value_lowering.cpp
  src/monomorphization.cpp
  src/ownership_check.cpp
  src/package_ctfe.cpp
  src/package_graph.cpp
  src/parallel_scheduler.cpp
  src/runtime_symbol_registry.cpp
  src/runtime_call_lowering.cpp
  src/semantic_ir.cpp
  src/source_ast.cpp
  src/source_lowering.cpp
  src/type_check.cpp
)
target_compile_features(zeno-stage0-core PUBLIC cxx_std_20)
target_compile_definitions(zeno-stage0-core PRIVATE
  ZENO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(zeno-stage0-core PUBLIC Threads::Threads)

add_executable(zeno src/cli_main.cpp)
target_compile_features(zeno PRIVATE cxx_std_20)
target_link_libraries(zeno PRIVATE zeno-stage0-core)
if(TARGET zeno-stage0-runtime-hosted)
  add_dependencies(zeno zeno-stage0-runtime-hosted)
endif()

if(BUILD_TESTING)
  set(zeno_llvm_hints "$ENV{LLVM_TOOLS_BINARY_DIR}")
  foreach(llvm_dir IN ITEMS "${LLVM_DIR}" "$ENV{LLVM_DIR}")
    if(llvm_dir)
      list(APPEND zeno_llvm_hints "${llvm_dir}/../../../bin")
    endif()
  endforeach()
  find_program(ZENO_LLVM_CLANG NAMES clang-22 clang
    HINTS ${zeno_llvm_hints} /opt/homebrew/opt/llvm@22/bin /usr/local/opt/llvm@22/bin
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
      api_summary semantic_ir mir_cfg_lowering ownership_check ctfe type_check
      llvm_lowering incremental_cache monomorphization package_ctfe
      parallel_scheduler effect_check fact_check c_bindgen c_bridge
      runtime_symbol_registry runtime_call_lowering manifest package_graph
      frontend name_resolver source_lowering)
    zeno_component_test(${component})
  endforeach()

  target_compile_definitions(zeno-frontend-test PRIVATE
    ZENO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
  target_compile_definitions(zeno-name-resolver-test PRIVATE
    ZENO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
  target_compile_definitions(zeno-source-lowering-test PRIVATE
    ZENO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

  foreach(component IN ITEMS c-bindgen runtime-call-lowering)
    target_compile_definitions(zeno-${component}-test PRIVATE ZENO_LLVM_CLANG="${ZENO_LLVM_CLANG}")
  endforeach()
  set_tests_properties(zeno-c-bridge PROPERTIES
    ENVIRONMENT "ZENO_LLVM_CLANG=${ZENO_LLVM_CLANG}")
  if(TARGET zeno-stage0-runtime-hosted)
    add_dependencies(zeno-llvm-lowering-test zeno-stage0-runtime-hosted)
    set_tests_properties(zeno-llvm-lowering PROPERTIES
      ENVIRONMENT "ZENO_LLVM_CLANG=${ZENO_LLVM_CLANG};ZENO_STAGE0_RUNTIME_LIB=$<TARGET_FILE:zeno-stage0-runtime-hosted>")
  else()
    set_tests_properties(zeno-llvm-lowering PROPERTIES
      ENVIRONMENT "ZENO_LLVM_CLANG=${ZENO_LLVM_CLANG}")
  endif()

  add_executable(zeno-cli-spec-test tests/cli_spec_test.cpp)
  target_compile_features(zeno-cli-spec-test PRIVATE cxx_std_20)
  add_dependencies(zeno-cli-spec-test zeno)
  add_test(NAME zeno-cli-spec
    COMMAND zeno-cli-spec-test $<TARGET_FILE:zeno> "${CMAKE_SOURCE_DIR}")
endif()
