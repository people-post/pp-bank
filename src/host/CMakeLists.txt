# The host's pieces (projects/host DESIGN): the teller both bindings hand calls to, the tick, the HTTP and Amp
# bindings, the operator's status page (pp-cpp-core's status server), and the link to the chain.
add_library(pp_bank_host STATIC
  AmpBinding.cpp
  BankNode.cpp
  DataFolder.cpp
  Host.cpp
  HostConfig.cpp
  HttpBinding.cpp
  LedgerClient.cpp
  LedgerLink.cpp
  SetupRun.cpp
  StatusPage.cpp
  Teller.cpp
  Ticker.cpp)
# The binary's internals, not a library another project links: no pp:: alias, no install interface; its headers sit
# under src/host/include, outside the public include/ (pp-bank's surface is pp::bank_contract and pp::bank_engine).
target_include_directories(pp_bank_host PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_link_libraries(pp_bank_host PUBLIC pp_bank_engine pp_bank_chain pp_amp_link pp::common PRIVATE pp::http pp_core_product_status pp_mesh)
pp_bank_apply_warnings(pp_bank_host)

pp_bank_add_tests(tests)
