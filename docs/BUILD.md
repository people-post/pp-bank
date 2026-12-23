# Building pp-bank

## On its own

```bash
cmake -S . -B build -G Ninja
cmake --build build --target pp_bank_all
ctest --test-dir build --output-on-failure
```

As the top-level project it builds its tests (`PP_BANK_BUILD_TESTS`, on by default there) and replays its fuzz
targets' seeds as tests. Its pins are in [`cmake/PpPins.cmake`](../cmake/PpPins.cmake): `-DPP_LEDGER_SOURCE_DIR=<checkout>`
builds against a local pp-ledger, and `-DPP_SIBLINGS_DIR=..` against checkouts beside this one.

## Inside another project

```cmake
include(FetchContent)
FetchContent_Declare(pp_bank GIT_REPOSITORY https://github.com/people-post/pp-bank.git GIT_TAG lib-vX.Y.Z)
FetchContent_MakeAvailable(pp_bank)   # or add_subdirectory(<checkout>), or pp_pin + pp_pin_make_available
target_link_libraries(your_target PRIVATE pp::bank_contract)
```

- **CMake** 3.24 or newer; C and C++ enabled; **C++20**, which it requires of its own targets only.
- **pp-ledger** lib-v7.2.0 or later (`pp::program_formats` for the contract, `pp::program` for the engine's series
  periods): a build that already has them keeps its own; one that pinned pp-ledger first keeps its tag.
- **For the binary only** (`PP_BANK_BUILD_BINARY`): pp-cpp-core's base and product capabilities (the status server
  `pp_core_product_status`, `pp::http` with TLS), **pp-cpp-amp** (`pp_amp_link`) and **pp-cpp-mesh** (`pp_mesh`): a
  build that has the targets keeps its own; without them pp-bank adds core's capabilities the way a node's root does,
  core's tests off. Its link to the chain needs pp-ledger lib-v7.6.0 or later, whose client names a refusal of the
  record itself (`E_TX_INVALID`, `E_TX_REFUSED`). A project that adds pp-bank for its libraries gets none of them.
- **Options:** `PP_BANK_BUILD_TESTS` and `PP_BANK_BUILD_BINARY` (the `pp-bank` binary and its host; both default on
  only as the top-level project), `PP_BANK_WARNINGS_AS_ERRORS` (its own targets; default: the shared
  `PP_WARNINGS_AS_ERRORS` when set, otherwise on only as the top-level project).
- It sets no cache value of anyone else's (core's capability root, when pp-bank adds it, keeps its own
  `PP_CAPABILITIES`) and no directory-wide definitions.

CI's `consumer` job builds [`cmake/consumers/basic`](../cmake/consumers/basic/CMakeLists.txt) this way, and configures
it again with the tests on.
