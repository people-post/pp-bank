# The bank's view of the chain (projects/ledger DESIGN § 1): pp-ledger's client with its checks, behind ChainView.
add_library(pp_bank_chain STATIC
  Anchor.cpp
  Answers.cpp
  Binding.cpp
  ClientChainView.cpp
  Closing.cpp
  Deposits.cpp
  Follower.cpp
  LinkedRun.cpp
  Proven.cpp
  Records.cpp
  RefusalWatch.cpp
  Payouts.cpp
  Rent.cpp
  Returns.cpp
  Setup.cpp
  programs/Bond.cpp
  programs/Challenge.cpp
  programs/Series.cpp
  programs/Vault.cpp)
# The binary's internals, like the host: no pp:: alias, no install interface.
target_include_directories(pp_bank_chain PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_link_libraries(pp_bank_chain PUBLIC pp_bank_engine pp_client pp_chain pp_operation)
pp_bank_apply_warnings(pp_bank_chain)

pp_bank_add_tests(tests)
