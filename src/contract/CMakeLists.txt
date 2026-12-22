# The contract (pp-specs contracts/bank): the bytes a bank and its customers both make and check. It uses only
# pp-ledger's shared formats (ledger/program Bytes, Statement, Tree, Owner; and, until they move there, Vault's
# depositReference and payoutPurpose), never the chain or the programs, so it can move down with them.
add_library(pp_bank_contract STATIC
  Account.cpp
  Calls.cpp
  Encoding.cpp
  Journal.cpp
  Leaves.cpp
  PaymentNote.cpp
  Receipt.cpp
  Refusal.cpp)
add_library(pp::bank_contract ALIAS pp_bank_contract)
target_include_directories(pp_bank_contract PUBLIC
  $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)
target_link_libraries(pp_bank_contract PUBLIC pp_program pp::crypto)
pp_bank_apply_warnings(pp_bank_contract)

pp_bank_add_tests(tests)
