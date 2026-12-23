add_executable(pp_bank_chain_test
  anchor_test.cpp
  answers_test.cpp
  binding_test.cpp
  closing_steps_test.cpp
  deposits_test.cpp
  follower_test.cpp
  linked_run_test.cpp
  payouts_test.cpp
  proven_test.cpp
  records_test.cpp
  refusal_watch_test.cpp
  rent_test.cpp
  returns_test.cpp
  setup_steps_test.cpp)
# The engine tests' people and book (src/engine/tests/TestBank.h).
target_include_directories(pp_bank_chain_test PRIVATE "${PROJECT_SOURCE_DIR}/src/engine/tests")
target_link_libraries(pp_bank_chain_test PRIVATE GTest::gtest GTest::gtest_main pp_bank_chain)
pp_bank_apply_warnings(pp_bank_chain_test)
gtest_discover_tests(pp_bank_chain_test DISCOVERY_TIMEOUT 60)
