execute_process(COMMAND "${MEASURE}" memory winheap RESULT_VARIABLE rc OUTPUT_VARIABLE report)
if(NOT rc STREQUAL "0" OR NOT report MATCHES "memory phase=boot_published requested=51560 " OR
   NOT report MATCHES "heap phase=boot_published [^\n]*allocator_inclusive=69744 ")
  message(FATAL_ERROR "Windows isolated baseline mismatch (${rc}):\n${report}")
endif()
message(STATUS "boot_published: 51560 requested / 69744 isolated allocator-inclusive bytes")
