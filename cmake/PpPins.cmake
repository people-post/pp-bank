# pp-bank's pin list: every people-post repository it builds against, at one release tag each, in one place
# (pp-specs cpp-source-layout CS016). The mechanism is cmake/PpFetchPin.cmake (pp-cpp-common's copy). In one configure
# the first pin of a repository wins.
#
# Bump a pin here, and only here. -D<PREFIX>_GIT_TAG=… overrides one tag for a build, -D<PREFIX>_SOURCE_DIR=… one
# library's source, -DPP_SIBLINGS_DIR=.. all of them (never in a packaged build).
include_guard(GLOBAL)
include(PpFetchPin)

#      repo               tag                used by
pp_pin(pp-cpp-common      TAG v1.14.1)       # Roe, the Value tree and JSON, LogId (CS029)
pp_pin(pp-cpp-crypto      TAG v2.2.0)        # ML-DSA-65 keys from a seed
pp_pin(pp-cpp-core        TAG v7.16.0)       # the host: pp::http (HTTPS), the status server, env helpers
pp_pin(pp-cpp-amp         TAG v9.13.0)       # the host: the request/reply server, the Amp binding
pp_pin(pp-cpp-mesh-types  TAG v2.6.0)        # the host: core's product capability and the mesh build on it
pp_pin(pp-cpp-mesh        TAG v14.8.0)       # the host: the bank's mesh peer (punch target only, operator metrics)
pp_pin(pp-cpp-third-party TAG v1.2.1)        # the journal's SQLite; tests: googletest
pp_pin(pp-ledger          TAG lib-v7.7.0)    # the shared formats (pp::program_formats); the series' periods (pp::program);
                                             # tests: the in-process test chain (pp::ledger_test_chain)
pp_pin(pp-specs           TAG v1.11.0)       # tests: the shared contracts' frozen vectors (bank_vectors.json)
pp_pins_from(pp-ledger)                      # the rest of pp-ledger's tested set (pp-cpp-amp, pp-cpp-third-party, …)
