# A minimal project that adds pp-bank the documented way (docs/BUILD.md), after its own googletest, as a project
# outside pp would (pp-specs cpp-source-layout CS019). CI configures and builds it; with -DPP_BANK_BUILD_TESTS=ON it
# also checks that pp-bank's tests take this googletest instead of adding a second one.
#
#   cmake -S cmake/consumers/basic -B build-consumer [-DPP_BANK_DIR=<checkout>]

cmake_minimum_required(VERSION 3.24)
project(pp_bank_consumer LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# The consumer's own googletest, made available before pp-bank.
include(FetchContent)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
FetchContent_Declare(googletest GIT_REPOSITORY https://github.com/google/googletest.git GIT_TAG v1.14.0)
FetchContent_MakeAvailable(googletest)

get_filename_component(_default_dir "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(PP_BANK_DIR "${_default_dir}" CACHE PATH "The pp-bank checkout to add")
add_subdirectory("${PP_BANK_DIR}" pp-bank)

if(TARGET pp_bank_contract_test AND NOT PP_BANK_BUILD_TESTS)
  message(FATAL_ERROR "pp-bank added its tests inside another project's build")
endif()
foreach(_dependency_test IN ITEMS pp_common_test pp_ledger_test)
  if(TARGET ${_dependency_test})
    message(FATAL_ERROR "a dependency of pp-bank added its tests (${_dependency_test}) inside another project's build")
  endif()
endforeach()

# The libraries alone: the binary's transports and core's product capabilities stay out of a library consumer.
foreach(_binary_only IN ITEMS pp_bank_host pp_mesh pp_core_product_status)
  if(TARGET ${_binary_only})
    message(FATAL_ERROR "pp-bank brought its binary's ${_binary_only} into a project that uses its libraries")
  endif()
endforeach()

add_executable(pp_bank_consumer main.cpp)
target_link_libraries(pp_bank_consumer PRIVATE pp::bank_contract)
