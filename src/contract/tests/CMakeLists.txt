add_executable(pp_bank_contract_test
  account_test.cpp
  calls_test.cpp
  encoding_test.cpp
  journal_test.cpp
  receipt_test.cpp
  vectors_test.cpp)
target_link_libraries(pp_bank_contract_test PRIVATE GTest::gtest GTest::gtest_main pp_bank_contract)
pp_bank_apply_warnings(pp_bank_contract_test)
# The published file the vectors test checks itself against: pp-specs' bank_vectors.json at the pinned tag.
target_compile_definitions(pp_bank_contract_test PRIVATE
  PP_BANK_VECTORS_PATH="${PP_SPECS_VECTORS_DIR}/bank_vectors.json")
gtest_discover_tests(pp_bank_contract_test DISCOVERY_TIMEOUT 60)
