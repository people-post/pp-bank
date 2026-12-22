# The pp-bank binary (projects/host DESIGN): the host's pieces started together.
add_executable(pp-bank main.cpp)
target_link_libraries(pp-bank PRIVATE pp_bank_host pp_core_product)
pp_bank_apply_warnings(pp-bank)
install(TARGETS pp-bank RUNTIME DESTINATION bin)

if(PP_BANK_BUILD_TESTS)
  # The binary itself: it names its build, and checks a settings file without starting.
  add_test(NAME pp_bank_version COMMAND pp-bank --version)
  set_tests_properties(pp_bank_version PROPERTIES PASS_REGULAR_EXPRESSION "^pp-bank ")
  add_test(NAME pp_bank_check_refuses_no_settings COMMAND pp-bank --check)
  set_tests_properties(pp_bank_check_refuses_no_settings PROPERTIES WILL_FAIL ON ENVIRONMENT "PP_BANK_CONFIG=")
endif()
