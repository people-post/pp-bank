add_executable(pp_bank_host_test
  host_test.cpp)
# The engine tests' people, book and authorizations (src/engine/tests/TestBank.h).
target_include_directories(pp_bank_host_test PRIVATE "${PROJECT_SOURCE_DIR}/src/engine/tests")
target_link_libraries(pp_bank_host_test PRIVATE GTest::gtest GTest::gtest_main pp_bank_host pp::http)
pp_bank_apply_warnings(pp_bank_host_test)
gtest_discover_tests(pp_bank_host_test DISCOVERY_TIMEOUT 60)
