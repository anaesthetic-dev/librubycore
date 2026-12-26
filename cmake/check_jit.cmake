cmake_minimum_required(VERSION 3.22)
file(MAKE_DIRECTORY "${ROOT}")
file(WRITE "${ROOT}/counter.rb" [=[def inc(n)
  n + 1
end
i = 0
while i < 64
  i = inc(i)
end
i
]=])
execute_process(COMMAND "${RUBYC}" compile "${ROOT}/counter.rb" -o "${ROOT}/counter.rbc"
  COMMAND_ERROR_IS_FATAL ANY TIMEOUT 15)
foreach(ext rb rbc)
  foreach(mode 0 1)
    set(ENV{RB_JIT_PROFILE} "${mode}")
    execute_process(COMMAND "${CORE}" "${ROOT}/counter.${ext}" OUTPUT_VARIABLE result
      OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_VARIABLE report COMMAND_ERROR_IS_FATAL ANY TIMEOUT 15)
    if(NOT result STREQUAL "64" OR (NOT mode AND NOT report STREQUAL ""))
      message(FATAL_ERROR "Unexpected CLI output [${result}] [${report}]")
    endif()
    if(mode AND (NOT report MATCHES "kind=method pc=0 hits=64 source=[^\n]*counter.rb:2"
        OR NOT report MATCHES "kind=loop pc=[0-9]+ hits=64 source=[^\n]*counter.rb:5"
        OR NOT report MATCHES "hot=2 threshold=64 dropped=0"))
      message(FATAL_ERROR "Unexpected ${ext} profile [${report}]")
    endif()
  endforeach()
endforeach()
