add_executable(pp_bank_host_test
  calls_vectors_test.cpp
  host_test.cpp
  ledger_link_test.cpp
  node_test.cpp
  setup_run_test.cpp
  setup_test.cpp
  tls_test.cpp)
# The engine tests' people, book and authorizations (src/engine/tests/TestBank.h); the scripted chain
# (src/chain/tests/TestChain.h).
target_include_directories(pp_bank_host_test PRIVATE "${PROJECT_SOURCE_DIR}/src/engine/tests"
                                                     "${PROJECT_SOURCE_DIR}/src/chain/tests")
target_link_libraries(pp_bank_host_test PRIVATE GTest::gtest GTest::gtest_main pp_bank_host pp::http)
pp_bank_apply_warnings(pp_bank_host_test)
# The calls' vector cases: pp-specs' bank_vectors.json at the pinned tag, its `calls` and `call_refused`.
target_compile_definitions(pp_bank_host_test PRIVATE PP_BANK_CALLS_PATH="${PP_SPECS_VECTORS_DIR}/bank_vectors.json")
gtest_discover_tests(pp_bank_host_test DISCOVERY_TIMEOUT 60)
