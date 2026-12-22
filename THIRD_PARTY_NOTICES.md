# Third-party notices: pp-bank

pp-bank carries no third-party code of its own that can reach a consumer's binary or package: nothing is vendored
here. What its libraries link comes through pp's repositories, pinned in `cmake/PpPins.cmake`, each with its own
notices file (pp-ledger, pp-cpp-crypto, pp-cpp-common, pp-cpp-third-party).

A product that pins this repository joins this file to its own notices, as for every repository it pins (pp-specs
cpp-source-layout CS023). `UPSTREAM.json` lists the components below, and `scripts/check_third_party_notices.py`
(pp-cpp-common's, copied unchanged) keeps this file in step with it and with what is vendored and fetched.

## Build and test only

### GoogleTest

- **Version:** 1.14.0 (tag `v1.14.0`)
- **Source:** https://github.com/google/googletest
- **Licence:** `BSD-3-Clause`
- **In this repository:** `cmake/consumers/basic/CMakeLists.txt`, the CI consumer check's own (pp-bank's tests take pp-cpp-third-party's)
- **Changed by pp:** no
