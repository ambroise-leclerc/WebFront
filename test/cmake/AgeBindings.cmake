# Makes a copy of the declarations out of date, as a renamed C++ function would (JourneyBindingsStale).
# Usage: cmake -DFILE=<webfront-bindings.d.ts> -P AgeBindings.cmake
file(APPEND "${FILE}" "// no longer what the application registers\n")
