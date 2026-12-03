# RunStartupTime.cmake accepts the `window shown` milestone on standard error or, as under xvfb-run, on standard output,
# and still fails without it (#750). A stand-in script plays the lifecycle program.
# Usage: cmake -DSOURCE_DIR=<repository> -DDIRECTORY=<scratch> -P CheckStartupTimeStreams.cmake
cmake_minimum_required(VERSION 3.25)
file(REMOVE_RECURSE "${DIRECTORY}")
file(MAKE_DIRECTORY "${DIRECTORY}")
set(shown "WebFront startup: window shown at 12 ms")
# message(STATUS) writes to standard output, a plain message() to standard error.
file(WRITE "${DIRECTORY}/stderr.cmake" "message(STATUS \"startup-time: ready 10 ms\")\nmessage(\"${shown}\")\n")
file(WRITE "${DIRECTORY}/stdout.cmake" "message(STATUS \"startup-time: ready 10 ms\")\nmessage(STATUS \"${shown}\")\n")
file(WRITE "${DIRECTORY}/missing.cmake" "message(STATUS \"startup-time: ready 10 ms\")\n")

foreach(case stderr stdout missing)
    execute_process(
        COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=${CMAKE_COMMAND};-P;${DIRECTORY}/${case}.cmake"
            "-DWORK_DIRECTORY=${DIRECTORY}" "-DSCRATCH=${DIRECTORY}/scratch" -DTEMPERATURE=cold -DLIMIT_MS=10000
            -P "${SOURCE_DIR}/test/cmake/RunStartupTime.cmake"
        RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(case STREQUAL "missing")
        if(status EQUAL 0 OR NOT error MATCHES "never reported its window as shown")
            message(FATAL_ERROR "A start without the milestone must fail:\n${output}${error}")
        endif()
    elseif(NOT status EQUAL 0)
        message(FATAL_ERROR "The milestone on ${case} was not accepted:\n${output}${error}")
    endif()
endforeach()
