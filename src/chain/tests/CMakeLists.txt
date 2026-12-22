add_executable(pp_bank_chain_test
  deposits_test.cpp
  follower_test.cpp
  linked_run_test.cpp
  proven_test.cpp)
target_link_libraries(pp_bank_chain_test PRIVATE GTest::gtest GTest::gtest_main pp_bank_chain)
pp_bank_apply_warnings(pp_bank_chain_test)
gtest_discover_tests(pp_bank_chain_test DISCOVERY_TIMEOUT 60)
