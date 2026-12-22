# The host's pieces (projects/host DESIGN): the teller both bindings hand calls to, the tick, the HTTP and Amp
# bindings, and the operator's status page (pp-cpp-core's status server).
add_library(pp_bank_host STATIC
  AmpBinding.cpp
  BankNode.cpp
  DataFolder.cpp
  Host.cpp
  HostConfig.cpp
  HttpBinding.cpp
  StatusPage.cpp
  Teller.cpp
  Ticker.cpp)
add_library(pp::bank_host ALIAS pp_bank_host)
target_include_directories(pp_bank_host PUBLIC
  $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)
target_link_libraries(pp_bank_host PUBLIC pp_bank_engine pp_amp_link pp::common PRIVATE pp::http pp_core_product_status pp_mesh)
pp_bank_apply_warnings(pp_bank_host)

pp_bank_add_tests(tests)
