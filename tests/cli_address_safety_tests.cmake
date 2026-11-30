if(NOT DEFINED NEXA_EXECUTABLE OR NOT EXISTS "${NEXA_EXECUTABLE}")
  message(FATAL_ERROR "Nexa CLI executable is missing: '${NEXA_EXECUTABLE}'")
endif()
if(NOT DEFINED TEST_WORK_DIR)
  set(TEST_WORK_DIR "${CMAKE_CURRENT_BINARY_DIR}")
endif()

set(input_file "${TEST_WORK_DIR}/nexa-cli-address-safety.stdin")
file(WRITE "${input_file}"
  "mem 0\n"
  "mem-write 0 7\n"
  "watch 0\n"
  "unwatch 0\n"
  "mem 65536\n"
  "mem-write 65536 42\n"
  "watch 65536\n"
  "unwatch 65536\n"
  "quit\n"
)

execute_process(
  COMMAND "${NEXA_EXECUTABLE}" console
  INPUT_FILE "${input_file}"
  OUTPUT_VARIABLE stdout
  ERROR_VARIABLE stderr
  RESULT_VARIABLE result
  TIMEOUT 10
)
file(REMOVE "${input_file}")

if(NOT result STREQUAL "0")
  message(FATAL_ERROR
    "Nexa CLI exited with '${result}'. stdout:\n${stdout}\nstderr:\n${stderr}")
endif()

foreach(expected
    "Usage: mem ADDRESS"
    "Usage: unwatch ADDRESS")
  string(FIND "${stdout}" "${expected}" found)
  if(found EQUAL -1)
    message(FATAL_ERROR "CLI stdout did not include expected rejection '${expected}'. stdout:\n${stdout}")
  endif()
endforeach()

foreach(expected
    "Usage: mem-write ADDRESS BYTE"
    "Usage: watch ADDRESS")
  string(FIND "${stderr}" "${expected}" found)
  if(found EQUAL -1)
    message(FATAL_ERROR "CLI stderr did not include expected rejection '${expected}'. stderr:\n${stderr}")
  endif()
endforeach()

foreach(expected
    "[0]=0"
    "Memory updated"
    "Watchpoint set")
  string(FIND "${stdout}" "${expected}" found)
  if(found EQUAL -1)
    message(FATAL_ERROR "CLI rejected or failed valid address 0 operation '${expected}'. stdout:\n${stdout}")
  endif()
endforeach()

message(STATUS "Nexa CLI accepts valid address 0 and rejects out-of-range address 65536")
