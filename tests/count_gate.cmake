# Test-count ratchet: the number of registered tests must never drop
# below the recorded baseline (tests/baseline_count.txt). Counts are
# read from the generated CTestTestfile of this directory.
if(NOT DEFINED TEST_FILE OR NOT DEFINED BASELINE_FILE)
  message(FATAL_ERROR "count_gate requires TEST_FILE and BASELINE_FILE")
endif()

file(READ "${BASELINE_FILE}" _baseline_raw)
string(STRIP "${_baseline_raw}" _baseline)
file(READ "${TEST_FILE}" _testfile)
string(REGEX MATCHALL "add_test\\(" _matches "${_testfile}")
list(LENGTH _matches _count)

message(STATUS "registered tests: ${_count} (baseline ${_baseline})")
if(_count LESS _baseline)
  message(FATAL_ERROR "test count dropped below baseline: ${_count} < ${_baseline}")
endif()
