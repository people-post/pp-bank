# The live end-to-end run's customers (projects/ledger DESIGN § 4): a program scripts/e2e/live.sh runs against a bank
# on pp-ledger's smoke network. Built with the tests, never a ctest: it takes hours.
add_executable(pp_bank_e2e pp_bank_e2e.cpp)
target_link_libraries(pp_bank_e2e PRIVATE pp_bank_engine pp::http)
pp_bank_apply_warnings(pp_bank_e2e)

# End to end on pp-ledger's test chain (projects/ledger DESIGN § 4): a ctest, the chain in its own process.
add_executable(pp_bank_test_chain_e2e_test test_chain_e2e_test.cpp client_chain_view_test.cpp)
target_include_directories(pp_bank_test_chain_e2e_test PRIVATE "${PROJECT_SOURCE_DIR}/src/engine/tests")
target_link_libraries(pp_bank_test_chain_e2e_test PRIVATE GTest::gtest GTest::gtest_main pp_bank_host
                                                          pp::ledger_test_chain)
pp_bank_apply_warnings(pp_bank_test_chain_e2e_test)
gtest_discover_tests(pp_bank_test_chain_e2e_test DISCOVERY_TIMEOUT 60)
