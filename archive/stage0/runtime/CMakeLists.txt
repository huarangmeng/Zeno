add_library(zeno-stage0-runtime-hosted STATIC
  allocator.cpp
  collections.cpp
  failure_abort.cpp
  failure_trap.cpp
  host_os.cpp
  sync.cpp
  task.cpp
  thread.cpp
)

target_compile_features(zeno-stage0-runtime-hosted PUBLIC cxx_std_20)
target_include_directories(zeno-stage0-runtime-hosted PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}"
)

find_package(Threads REQUIRED)
target_link_libraries(zeno-stage0-runtime-hosted PUBLIC Threads::Threads)

add_library(zeno-stage0-runtime-freestanding STATIC
  failure_trap.cpp
)

target_compile_features(zeno-stage0-runtime-freestanding PUBLIC cxx_std_20)
target_include_directories(zeno-stage0-runtime-freestanding PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}"
)
target_compile_options(zeno-stage0-runtime-freestanding PRIVATE
  -ffreestanding
  -fno-exceptions
  -fno-rtti
)

if(BUILD_TESTING)
  add_executable(zeno-stage0-runtime-smoke
    tests/smoke.cpp
  )
  target_compile_features(zeno-stage0-runtime-smoke PRIVATE cxx_std_20)
  target_link_libraries(zeno-stage0-runtime-smoke PRIVATE
    zeno-stage0-runtime-hosted
  )
  add_test(NAME zeno-stage0-runtime COMMAND zeno-stage0-runtime-smoke)

  add_executable(zeno-stage0-collections-smoke
    tests/collections_smoke.cpp
  )
  target_compile_features(zeno-stage0-collections-smoke PRIVATE cxx_std_20)
  target_link_libraries(zeno-stage0-collections-smoke PRIVATE
    zeno-stage0-runtime-hosted
  )
  add_test(NAME zeno-stage0-collections COMMAND zeno-stage0-collections-smoke)

  add_executable(zeno-stage0-task-sync-smoke
    tests/task_sync_smoke.cpp
  )
  target_compile_features(zeno-stage0-task-sync-smoke PRIVATE cxx_std_20)
  target_link_libraries(zeno-stage0-task-sync-smoke PRIVATE
    zeno-stage0-runtime-hosted
  )
  add_test(NAME zeno-stage0-task-sync COMMAND zeno-stage0-task-sync-smoke)

  add_executable(zeno-stage0-host-os-smoke
    tests/host_os_smoke.cpp
  )
  target_compile_features(zeno-stage0-host-os-smoke PRIVATE cxx_std_20)
  target_link_libraries(zeno-stage0-host-os-smoke PRIVATE
    zeno-stage0-runtime-hosted
  )
  add_test(NAME zeno-stage0-host-os COMMAND zeno-stage0-host-os-smoke)

  # The smoke tests exercise runtime calls inside assert(), including setup.
  foreach(test_target IN ITEMS zeno-stage0-runtime-smoke
                               zeno-stage0-collections-smoke
                               zeno-stage0-task-sync-smoke
                               zeno-stage0-host-os-smoke)
    target_compile_options(${test_target} PRIVATE -UNDEBUG)
  endforeach()
endif()
