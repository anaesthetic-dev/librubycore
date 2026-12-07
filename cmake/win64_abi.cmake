set(abi_dir "${PROJECT_BINARY_DIR}/generated/abi-win64")
set(abi_header "${abi_dir}/rb_asm_offsets.h")
set(abi_obj "${abi_dir}/win64_probe.obj")
set(slice_obj "${abi_dir}/win64_slice.obj")
set(abi_src "${PROJECT_SOURCE_DIR}/tests/asm")
set(layout_src "${PROJECT_SOURCE_DIR}/asm/offsets.c")
set(abi_target -target x86_64-pc-windows-msvc)
set(abi_cflags -ffreestanding -std=c11 -Wall -Wextra -Werror -pedantic "-DRB_CALL_CACHE_SIZE=${RB_CALL_CACHE_SIZE}")
if(RB_WIN64_ADD AND RB_FAST_FIXNUM AND RB_CALL_CACHE_SIZE)
  set(slice_define RB_WIN64_ADD)
  set(slice_flag -DRB_WIN64_ADD)
endif()
if(RB_LAYOUT_CLANG)
  add_custom_command(OUTPUT "${abi_header}" BYPRODUCTS "${abi_dir}/offsets.ll"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${abi_dir}"
    COMMAND "${RB_LAYOUT_CLANG}" ${abi_target} ${abi_cflags} ${slice_flag} -S -emit-llvm "${layout_src}" -o "${abi_dir}/offsets.ll"
    COMMAND "${CMAKE_COMMAND}" "-DIR=${abi_dir}/offsets.ll" "-DOUTPUT=${abi_header}" -P "${PROJECT_SOURCE_DIR}/cmake/asm_offsets.cmake"
    DEPENDS "${layout_src}" asm/offsets.def src/rb_machine.h src/rb_opcode.h src/rb_core.h src/rb_value.h include/ruby_core.h cmake/asm_offsets.cmake VERBATIM)
  add_custom_command(OUTPUT "${abi_obj}"
    COMMAND "${RB_LAYOUT_CLANG}" ${abi_target} ${abi_cflags} ${slice_flag} -DRB_CHECK_ASM_OFFSETS "-I${abi_dir}" -fsyntax-only "${layout_src}"
    COMMAND "${RB_LAYOUT_CLANG}" ${abi_target} "-I${abi_dir}" -c "${abi_src}/win64_probe.S" -o "${abi_obj}"
    DEPENDS "${abi_header}" "${abi_src}/win64_probe.S" "${abi_src}/cookies.h" VERBATIM)
  add_custom_command(OUTPUT "${slice_obj}"
    COMMAND "${RB_LAYOUT_CLANG}" ${abi_target} ${slice_flag} "-I${abi_dir}" -c "${PROJECT_SOURCE_DIR}/asm/win64_slice.S" -o "${slice_obj}"
    DEPENDS "${abi_header}" asm/win64_slice.S asm/win64_add.inc VERBATIM)
  add_custom_target(check-win64-asm DEPENDS "${abi_obj}" "${slice_obj}")
endif()
if(RB_CHECK_WIN64_ABI)
  if(NOT RB_BUILD_TESTS OR NOT WIN32 OR CMAKE_CROSSCOMPILING OR NOT RB_LAYOUT_CLANG)
    message(FATAL_ERROR "RB_CHECK_WIN64_ABI needs a native Windows x64 test build and Clang's integrated assembler")
  endif()
  set_source_files_properties("${abi_obj}" "${slice_obj}" PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
  add_library(rb_win64_layout OBJECT "${layout_src}" "${abi_header}")
  rb_target(rb_win64_layout)
  target_include_directories(rb_win64_layout PRIVATE "${abi_dir}")
  target_compile_definitions(rb_win64_layout PRIVATE RB_CHECK_ASM_OFFSETS ${slice_define})
  rb_program(win64-abi "${abi_src}/win64_abi.c" "${abi_obj}" "${slice_obj}" $<TARGET_OBJECTS:rb_win64_layout>)
  add_test(NAME win64-abi COMMAND win64-abi)

  # Substitute only the VM translation unit; the reference and trial link
  # the same production archive. Only the differential uses a counted entry.
  foreach(entry rb_win64_slice rb_observed_slice)
    add_library(${entry}_vm OBJECT src/rb_vm.c)
    add_dependencies(${entry}_vm rb_win64_layout)
    rb_target(${entry}_vm)
    target_compile_definitions(${entry}_vm PRIVATE RB_WIN64_SLICE=${entry} ${slice_define})
  endforeach()
  target_compile_definitions(rb_observed_slice_vm PRIVATE RB_COUNT_SLICE)
  set(trial $<TARGET_OBJECTS:rb_win64_slice_vm> "${slice_obj}")
  rb_program(ruby-core-win64 tools/ruby_core.c ${trial})
  if(RB_BUILD_TOOLS)
    rb_program(ruby-measure-win64 tools/measure.c ${trial})
    rb_program(ruby-steady-win64 tools/steady.c ${trial})
  endif()
  rb_program(core-test-win64 $<TARGET_OBJECTS:rb_test_cases> ${trial})
  if(NOT RB_FMOD_IN_CRT)
    target_link_libraries(core-test-win64 PRIVATE m)
  endif()
  add_test(NAME core-test-win64 COMMAND core-test-win64)
  set_tests_properties(core-test-win64 PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
  add_test(NAME examples-win64 COMMAND "${CMAKE_COMMAND}" "-DRUBY_CORE=$<TARGET_FILE:ruby-core-win64>"
    "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}" -P "${PROJECT_SOURCE_DIR}/cmake/run_examples.cmake")
  set(boundaries "${abi_src}/slice_boundaries.c" $<TARGET_OBJECTS:rb_gc_observer>)
  rb_program(slice-reference ${boundaries})
  rb_program(slice-observed ${boundaries} $<TARGET_OBJECTS:rb_observed_slice_vm> "${slice_obj}")
  target_compile_definitions(slice-observed PRIVATE RB_COUNT_SLICE ${slice_define})
  add_test(NAME win64-slice-diff COMMAND "${CMAKE_COMMAND}" "-DREFERENCE=$<TARGET_FILE:slice-reference>"
    "-DTRIAL=$<TARGET_FILE:slice-observed>" -P "${PROJECT_SOURCE_DIR}/cmake/compare_slice.cmake")
endif()
