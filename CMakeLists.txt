cmake_minimum_required(VERSION 3.24)
project(pp-bank VERSION 0.2.0 LANGUAGES C CXX)
# The version pp-cpp-core's product capability names (its build info), read by PpCapabilitiesRoot.
set(PP_VERSION "0.2.0")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Tests are this repository's own CI's: on when it is the top-level project, off inside another project's build
# (pp-specs cpp-source-layout CS014).
option(PP_BANK_BUILD_TESTS "Build pp-bank's tests" ${PROJECT_IS_TOP_LEVEL})
option(PP_BANK_BUILD_BINARY "Build the pp-bank binary and its host (src/host, src/app)" ${PROJECT_IS_TOP_LEVEL})
if(DEFINED PP_WARNINGS_AS_ERRORS)
  set(_pp_bank_werror_default ${PP_WARNINGS_AS_ERRORS})
else()
  set(_pp_bank_werror_default ${PROJECT_IS_TOP_LEVEL})
endif()
option(PP_BANK_WARNINGS_AS_ERRORS "Treat compiler warnings as errors for pp-bank's targets" ${_pp_bank_werror_default})

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PpPins.cmake")

# pp-ledger's library: its own apps, HTTP server and tests stay off inside another project (its defaults, CS014). With
# pp-bank's tests and binary, its in-process test chain too: a test helper, never its tests (projects/ledger DESIGN § 4).
if(PP_BANK_BUILD_TESTS AND PP_BANK_BUILD_BINARY)
  set(PP_LEDGER_BUILD_TEST_CHAIN ON)
endif()
if(NOT TARGET pp::program_formats OR NOT TARGET pp::program)
  pp_pin_make_available(pp-ledger)
endif()
foreach(_pp_bank_ledger_target IN ITEMS pp::program_formats pp::program)
  if(NOT TARGET ${_pp_bank_ledger_target})
    message(FATAL_ERROR "pp-bank requires target ${_pp_bank_ledger_target} from pp-ledger (lib-v7.2.0 or later)")
  endif()
endforeach()

function(pp_bank_apply_warnings target)
  if(MSVC)
    target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(${target} PRIVATE /W4 /wd4100)
    if(PP_BANK_WARNINGS_AS_ERRORS)
      target_compile_options(${target} PRIVATE /WX)
    endif()
  elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU|AppleClang")
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wno-missing-field-initializers -Wno-unused-parameter)
    if(PP_BANK_WARNINGS_AS_ERRORS)
      target_compile_options(${target} PRIVATE -Werror)
    endif()
  endif()
endfunction()

# The engine's journal is SQLite, from pp-cpp-third-party (its notices are that repository's), unless the build has one.
if(NOT TARGET SQLite::SQLite3 OR (PP_BANK_BUILD_TESTS AND NOT TARGET GTest::gtest))
  pp_pin_make_available(pp-cpp-third-party FILES_ONLY)
  pp_pin_source_dir(pp-cpp-third-party _pp_bank_third_party)
endif()
if(NOT TARGET SQLite::SQLite3)
  include("${_pp_bank_third_party}/cmake/PpThirdPartySqlite.cmake")
endif()

# The binary and its host (src/host, src/app) bind the transports to the engine, so only they bring them: a project that
# adds pp-bank for its libraries gets the contract and the engine with their own dependencies alone.
if(PP_BANK_BUILD_BINARY)
  # pp-cpp-core's base and product capabilities (the status server, env helpers, OsDirLock), added the way a node's
  # root adds them (core's cmake/PpCapabilitiesRoot.cmake), core's tests off; pp::http with TLS, set before core's
  # folders include it. A build that has the status server already keeps its own.
  if(NOT TARGET pp_core_product_status)
    pp_pin_make_available(pp-cpp-core FILES_ONLY)
    pp_pin_source_dir(pp-cpp-core _pp_bank_core)
    list(APPEND CMAKE_MODULE_PATH "${_pp_bank_core}/cmake")
    set(PP_CORE_HTTP_TLS ON)
    set(PP_CORE_BUILD_TESTS OFF)
    set(PP_CORE_TESTING OFF)
    set(PP_CAPABILITIES_DEFAULT product)
    set(PP_APP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
    include(CompilerCache)
    include(PpCapabilitiesRoot)
  endif()
  # The Amp binding's request/reply server, and the bank's mesh peer on it.
  if(NOT TARGET pp_amp_link)
    pp_pin_make_available(pp-cpp-amp)
  endif()
  if(NOT TARGET pp_mesh)
    pp_pin_make_available(pp-cpp-mesh)
  endif()
endif()

if(PP_BANK_BUILD_TESTS)
  enable_testing()
  # Tests are listed when ctest runs, not after each build: CMake 4.4's post-build listing leaves the target out of its
  # file's name, so two test binaries in one directory race for one file in a parallel build.
  set(CMAKE_GTEST_DISCOVER_TESTS_DISCOVERY_MODE PRE_TEST)
  if(NOT TARGET GTest::gtest)
    include("${_pp_bank_third_party}/cmake/PpThirdPartyGoogletest.cmake")
  endif()
  include(GoogleTest)
  # pp-specs' frozen vectors at the pinned tag, which the tests read (files only).
  pp_pin_make_available(pp-specs FILES_ONLY)
  pp_pin_source_dir(pp-specs _pp_bank_specs)
  set(PP_SPECS_VECTORS_DIR "${_pp_bank_specs}/vectors")
endif()

# Test folders come in through one function that asks whether tests are on (CS008).
function(pp_bank_add_tests dir)
  if(PP_BANK_BUILD_TESTS)
    add_subdirectory(${dir})
  endif()
endfunction()

add_subdirectory(src/contract)
add_subdirectory(src/engine)
if(PP_BANK_BUILD_BINARY)
  add_subdirectory(src/chain)
  add_subdirectory(src/host)
  add_subdirectory(src/app)
  pp_bank_add_tests(src/e2e)
endif()

# Fuzz targets of the decoders of outside bytes (CS027): libFuzzer with -DPP_FUZZ=ON (clang), a replay of their seeds
# in every other build.
pp_bank_add_tests(tests/fuzz)

# What CI builds: pp-bank's own targets and what they link, not every library its pins define.
add_custom_target(pp_bank_all)
add_dependencies(pp_bank_all pp_bank_contract pp_bank_engine)
if(PP_BANK_BUILD_BINARY)
  add_dependencies(pp_bank_all pp_bank_chain pp_bank_host pp-bank)
endif()
if(PP_BANK_BUILD_TESTS)
  add_dependencies(pp_bank_all pp_bank_contract_test pp_bank_engine_test pp_fuzz_targets)
  if(PP_BANK_BUILD_BINARY)
    add_dependencies(pp_bank_all pp_bank_chain_test pp_bank_host_test pp_bank_test_chain_e2e_test pp_bank_e2e)
  endif()
endif()
