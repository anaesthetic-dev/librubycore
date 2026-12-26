cmake_minimum_required(VERSION 3.22)
unset(ENV{RB_JIT})
unset(ENV{RB_JIT_CODE_LIMIT})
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

# A single send in the hot loop can quicken even with RB_CALL_CACHE_SIZE=1.
file(WRITE "${ROOT}/native.rb" "s=0; 300.times { i=0; while i<1; i=1; end; s=s+i }; s\n")
execute_process(COMMAND "${RUBYC}" compile "${ROOT}/native.rb" -o "${ROOT}/native.rbc"
  COMMAND_ERROR_IS_FATAL ANY TIMEOUT 15)
set(ENV{RB_JIT_PROFILE} "1")
foreach(ext rb rbc)
  foreach(mode direct copy)
    set(ENV{RB_JIT} "${mode}")
    foreach(limit 0 4096)
      set(ENV{RB_JIT_CODE_LIMIT} "${limit}")
      execute_process(COMMAND "${CORE}" "${ROOT}/native.${ext}" OUTPUT_VARIABLE result
        OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_VARIABLE report COMMAND_ERROR_IS_FATAL ANY TIMEOUT 15)
      if(NOT result STREQUAL "300" OR NOT report MATCHES "kind=loop pc=[0-9]+ hits=300 ")
        message(FATAL_ERROR "Wrong ${ext} loop result or count [${result}] [${report}]")
      endif()
      if(report MATCHES "native_available=1 " AND limit AND (TEMPLATES OR mode STREQUAL "direct"))
        if(NOT report MATCHES "jit_native backend=${mode} [^\n]*compiled=1 [^\n]*iterations=[1-9][0-9]* "
           OR NOT report MATCHES "committed=4096 peak=4096 limit=4096 ")
          message(FATAL_ERROR "Missing ${ext} ${mode} loop [${report}]")
        endif()
      elseif(report MATCHES "jit_native ")
        message(FATAL_ERROR "Unexpected native code [${report}]")
      endif()
    endforeach()
  endforeach()
endforeach()

# The image must rebuild the same branch observations without retaining a
# pointer, counter or executable byte from the process that compiled it.
file(WRITE "${ROOT}/branch.rb" [=[i = 0
total = 0
while i < 500
  i = i + 1
  raise "cold" if i == 900
  total = total + 5 if i == 410
  total = total + 1
end
total
]=])
execute_process(COMMAND "${RUBYC}" compile "${ROOT}/branch.rb" -o "${ROOT}/branch.rbc"
  COMMAND_ERROR_IS_FATAL ANY TIMEOUT 15)
set(ENV{RB_JIT_CODE_LIMIT} "4096")
foreach(ext rb rbc)
  foreach(mode direct copy)
    set(ENV{RB_JIT} "${mode}")
    execute_process(COMMAND "${CORE}" "${ROOT}/branch.${ext}" OUTPUT_VARIABLE result
      OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_VARIABLE report COMMAND_ERROR_IS_FATAL ANY TIMEOUT 15)
    if(NOT result STREQUAL "505" OR NOT report MATCHES "kind=loop pc=[0-9]+ hits=500 ")
      message(FATAL_ERROR "Wrong ${ext} side exit [${result}] [${report}]")
    endif()
    if(CACHE_SIZE GREATER_EQUAL 16 AND report MATCHES "native_available=1 "
       AND (TEMPLATES OR mode STREQUAL "direct"))
      if(NOT report MATCHES "jit_native backend=${mode} [^\n]*side_exits=1 recompiled=0 "
         OR NOT report MATCHES " skipped=[1-9][0-9]* ")
        message(FATAL_ERROR "Missing ${ext} ${mode} side exit [${report}]")
      endif()
    endif()
  endforeach()
endforeach()
