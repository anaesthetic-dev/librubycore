# Ninja may run CMake's glob-directory check without rebuilding any output.
cmake_minimum_required(VERSION 3.22)
execute_process(COMMAND "${CMAKE_COMMAND}" --build "${BINARY_DIR}" --target ruby-core
  COMMAND_ERROR_IS_FATAL ANY OUTPUT_VARIABLE output OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT output MATCHES "(^|\n)ninja: no work to do\\.$")
  message(FATAL_ERROR "A second CLI build did work:\n${output}")
endif()
