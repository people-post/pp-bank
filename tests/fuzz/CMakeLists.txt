# Fuzz targets of pp-bank's decoders of outside bytes (pp-specs cpp-source-layout CS027), built by pp-cpp-common's
# pp_fuzz_target() (its docs/FUZZ.md): with -DPP_FUZZ=ON (clang) libFuzzer runs each from a fixed seed on every pull
# request; in every other build each replays its seeds as a test. README.md lists the decoders and their targets.

if(NOT COMMAND pp_fuzz_target)
  message(FATAL_ERROR "pp-bank's fuzz targets need pp_fuzz_target() from pp-cpp-common >= v1.14.0")
endif()

foreach(_target IN ITEMS journal account_id payment_note calls)
  pp_fuzz_target(pp_bank_fuzz_${_target}
    SOURCES ${_target}_fuzz.cpp
    LINK pp_bank_contract
    SEEDS ${_target})
endforeach()
