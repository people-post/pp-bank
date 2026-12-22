# Releasing pp-bank

Every PR lands on `main` (merge commits; the `required` check of [build CI](../.github/workflows/build.yml) and one
approving review). A release is the last commit of the feature PR it releases: it moves `project(pp-bank VERSION …)`
in `CMakeLists.txt`. Once every check of that PR has passed, its merge commit is tagged (annotated), without waiting
for main's build.

- **`lib-vX.Y.Z`:** the libraries (`pp::bank_contract`, later the engine's), for a project that links them. Semver
  on everything under `include/bank/`, by path, name and meaning: a change that breaks a consumer's build is a major.
- **`vX.Y.Z`:** the `pp-bank` binary. Its host pieces (`src/host/include/`) are internal: no semver on them.

**The vectors:** a change that adds cases writes them with `PP_WRITE_BANK_VECTORS` and brings the file to pp-specs
`vectors/` by pull request, its sha256 in `manifest.json`; this repository's tests then read it at the pinned pp-specs
tag.

**Pins:** pp-ledger at a `lib-v*` tag; each pin moves here first, then the tag.
