# pp-bank's fuzz targets

Every decoder of bytes someone else wrote has a fuzz target (pp-specs cpp-source-layout CS027, § 15). They are built
by pp-cpp-common's `pp_fuzz_target()` (its `docs/FUZZ.md`): in the fuzz build (`-DPP_FUZZ=ON`, clang, the sanitizers)
each runs its seeds and a fixed number of inputs from a fixed seed; in every other build each replays its seeds as a
test.

```sh
CC=clang CXX=clang++ cmake -S . -B build-fuzz -DCMAKE_BUILD_TYPE=Release -DPP_FUZZ=ON \
  -DCMAKE_C_FLAGS="-fsanitize=address,undefined,fuzzer-no-link -fno-sanitize-recover=undefined -fno-omit-frame-pointer" \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined,fuzzer-no-link -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
cmake --build build-fuzz --target pp_fuzz_targets
ctest --test-dir build-fuzz -L fuzz --output-on-failure
```

| Who sends it | Decoder | Target |
|---|---|---|
| A bank, in a receipt or a statement | `Entry::decode`, `Leg::decode` (what decodes encodes back to the same bytes) | `journal` |
| A caller, a payer, a card | `AccountId::parse`, `fromBase64Url`, `fromDecimal` (what parses prints back the same) | `account_id` |
| A payer's app | `PaymentNote::fromJson` | `payment_note` |
| A caller | `SignedCall::fromJson`, the first byte picking the call (what reads reads back the same, same signed bytes) | `calls` |

pp-ledger's own formats the contract carries (statements, authorizations, paths) have their targets in pp-ledger.

## Seeds

`tests/fuzz/<target>/`, one input per file, taken from the vectors (`src/contract/tests/vectors_test.cpp`): the
journal's start with a byte that picks the decoder (even: an entry's body, odd: a leg); the calls' with the call's index
in `CallName`, then a body (`calls_test.cpp`'s forms, a stand-in signature). An input kept after a fault is
named for what it found and stays.
