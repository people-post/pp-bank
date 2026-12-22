add_executable(pp_bank_contract_test
  account_test.cpp
  calls_test.cpp
  encoding_test.cpp
  journal_test.cpp
  receipt_test.cpp
  vectors_test.cpp)
target_link_libraries(pp_bank_contract_test PRIVATE GTest::gtest GTest::gtest_main pp_bank_contract)
pp_bank_apply_warnings(pp_bank_contract_test)
gtest_discover_tests(pp_bank_contract_test DISCOVERY_TIMEOUT 60)
