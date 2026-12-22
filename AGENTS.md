# Agent guide for pp-bank

Read the [common agent guide](https://github.com/people-post/pp-specs/blob/main/agents/COMMON.md) first. This file adds
what is specific to this repository.

## What this repository is

A small bank anyone may run beside a node: accounts in `pp_credit` held 1:1 in a vault on pp-ledger, every movement
answered by a signed receipt, and each period's books committed on the ledger, so every customer checks its own
balance and anyone can slash a bank that cheats. The design is pp-specs
[programs/bank](https://github.com/people-post/pp-specs/tree/main/programs/bank) (BA001–BA018); its bytes are
`contracts/bank` there, with `vectors/bank_vectors.json`, which this repository writes.

By module (`include/bank/<module>/`, `src/<module>/`, `namespace pp::bank::<module>`; the host's headers are internal,
under `src/host/include/bank/host/`):

- **`contract`:** the bytes a bank and its customers both make and check: an account's key and id, the journal's
  entries and legs, receipts as pp-ledger leaf statements, the tree's leaves, payment notes, and the calls: each
  call's signed bytes and request body, and the refusals. It uses only pp-ledger's shared formats (`ledger/program`
  Bytes, Statement, Tree, Owner) and pp-cpp-crypto's ML-DSA, never the chain or the programs, so it can move down into
  pp-cpp-core's payment capability with them. Until pp-ledger moves `depositReference` and `payoutPurpose` into
  Owner.h, those two come from Vault.h, and each include says so.

- **`engine`:** the bank's state and the rules of its calls, the journal (SQLite), the receipts it signs, the standby
  ([projects/engine/DESIGN.md](projects/engine/DESIGN.md)).
- **`host`:** the engine behind CALLS' two bindings: the teller both hand calls to, the tick, HTTP on pp-cpp-core's
  `pp::http`, Amp on pp-cpp-amp's request/reply server, the operator's status page on core's status server
  ([projects/host/DESIGN.md](projects/host/DESIGN.md)). The settings, the data folder
  ([docs/CONFIGURATION.md](docs/CONFIGURATION.md)), the bank's mesh peer, and the `pp-bank` binary (`src/app`) that
  starts them together.

Commitments, the vault and the bond come with phase 3 (programs/bank DESIGN § 10).

## What it builds on

pp-ledger's library at a `lib-v*` tag, with pp-cpp-common and pp-cpp-crypto, pinned in `cmake/PpPins.cmake`; the
host adds pp-cpp-core's base and product capabilities (the status server, `pp::http` with TLS), pp-cpp-amp and
pp-cpp-mesh; the rest of pp-ledger's tested set through `pp_pins_from(pp-ledger)`. The journal is
pp-cpp-third-party's SQLite, and the tests use its googletest.

## Docs

- [README.md](README.md): what the bank is.
- [docs/BUILD.md](docs/BUILD.md): building alone and inside another project.
- [docs/CONFIGURATION.md](docs/CONFIGURATION.md): the binary's settings, environment and data folder.
- [docs/RELEASE.md](docs/RELEASE.md): tags and pins.
- [tests/fuzz/README.md](tests/fuzz/README.md): the decoders and their fuzz targets.

## Build, test and checks

```bash
cmake -S . -B build -G Ninja && cmake --build build --target pp_bank_all && ctest --test-dir build --output-on-failure
./scripts/check_format.sh                 # clang-format 23.1.5; --fix to format
./scripts/check_common_cmake_copies.sh    # cmake/PpFetchPin.cmake is pp-cpp-common's, at the pin
python3 scripts/check_third_party_notices.py
PP_WRITE_BANK_VECTORS=/tmp/bank_vectors.json ./build/src/contract/tests/pp_bank_contract_test   # the vectors
```

`pp_bank_all` builds pp-bank's targets and what they link, not every library pp-ledger defines. CI builds and tests on
Linux, Windows and macOS, runs the tests under ASan and UBSan, runs the fuzz targets under libFuzzer and builds
`cmake/consumers/basic`.

## Rules here

- **The contract's bytes are pp-specs'.** A change to a format, a size or a verdict is a contract change: it goes to
  pp-specs `contracts/bank` first. The vectors only grow; a published case never changes. The tests read the file
  at the pinned pp-specs tag and fail on any difference from what the code makes; a new case lands in pp-specs and
  its tag before the pin moves.
- **pp-ledger's formats come from pp-ledger's code.** Never a second encoder of a leaf statement, an owned leaf, a
  credit list, a tree path or an authorization here.
- **Decoders of outside bytes have fuzz targets** (CS027), and a log line names an account only through `LogId`
  (CS029). A library hands over data, not sentences (CS026); time is handed in (CS028); a new interface takes ids as
  types (CS030).
- **Consumers build with warnings as errors:** deprecate in the doc comment, not with `[[deprecated]]`.
