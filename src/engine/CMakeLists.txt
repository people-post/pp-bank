# The engine (projects/engine DESIGN): the bank's state and the rules of its calls, the journal, the calls' answers.
add_library(pp_bank_engine STATIC
  Bank.cpp
  Book.cpp
  Effects.cpp
  Records.cpp
  Journal.cpp
  OwnedLeaf.cpp
  PeriodTree.cpp
  Periods.cpp
  Standby.cpp)
add_library(pp::bank_engine ALIAS pp_bank_engine)
target_include_directories(pp_bank_engine PUBLIC
  $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)
# The series' periods (ledger/program Series.h) are the programs' own, so the engine, unlike the contract, links them.
target_link_libraries(pp_bank_engine PUBLIC pp_bank_contract pp::program PRIVATE SQLite::SQLite3)
pp_bank_apply_warnings(pp_bank_engine)

pp_bank_add_tests(tests)
