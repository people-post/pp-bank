add_executable(pp_bank_engine_test
  bank_test.cpp
  book_test.cpp
  deposits_test.cpp
  journal_test.cpp
  periods_test.cpp
  records_test.cpp
  refs_test.cpp)
target_link_libraries(pp_bank_engine_test PRIVATE GTest::gtest GTest::gtest_main pp_bank_engine)
pp_bank_apply_warnings(pp_bank_engine_test)
gtest_discover_tests(pp_bank_engine_test DISCOVERY_TIMEOUT 60)
