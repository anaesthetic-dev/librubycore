set(abi_dir "${PROJECT_BINARY_DIR}/generated/abi-win64")
set(abi_header "${abi_dir}/rb_asm_offsets.h")
set(abi_obj "${abi_dir}/win64_probe.obj")
set(abi_src "${PROJECT_SOURCE_DIR}/tests/asm")
set(layout_src "${PROJECT_SOURCE_DIR}/asm/offsets.c")
set(abi_target -target x86_64-pc-windows-msvc)
set(abi_cflags -ffreestanding -std=c11 -Wall -Wextra -Werror -pedantic "-DRB_CALL_CACHE_SIZE=${RB_CALL_CACHE_SIZE}")
if(RB_LAYOUT_CLANG)
  add_custom_command(OUTPUT "${abi_header}" BYPRODUCTS "${abi_dir}/offsets.ll"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${abi_dir}"
    COMMAND "${RB_LAYOUT_CLANG}" ${abi_target} ${abi_cflags} -S -emit-llvm "${layout_src}" -o "${abi_dir}/offsets.ll"
    COMMAND "${CMAKE_COMMAND}" "-DIR=${abi_dir}/offsets.ll" "-DOUTPUT=${abi_header}" -P "${PROJECT_SOURCE_DIR}/cmake/asm_offsets.cmake"
    DEPENDS "${layout_src}" asm/offsets.def src/rb_machine.h src/rb_value.h include/ruby_core.h cmake/asm_offsets.cmake VERBATIM)
  add_custom_command(OUTPUT "${abi_obj}"
    COMMAND "${RB_LAYOUT_CLANG}" ${abi_target} ${abi_cflags} -DRB_CHECK_ASM_OFFSETS "-I${abi_dir}" -fsyntax-only "${layout_src}"
    COMMAND "${RB_LAYOUT_CLANG}" ${abi_target} "-I${abi_dir}" -c "${abi_src}/win64_probe.S" -o "${abi_obj}"
    DEPENDS "${abi_header}" "${abi_src}/win64_probe.S" "${abi_src}/cookies.h" VERBATIM)
  add_custom_target(check-win64-asm DEPENDS "${abi_obj}")
endif()
if(RB_CHECK_WIN64_ABI)
  if(NOT RB_BUILD_TESTS OR NOT WIN32 OR CMAKE_CROSSCOMPILING OR NOT RB_LAYOUT_CLANG)
    message(FATAL_ERROR "RB_CHECK_WIN64_ABI needs a native Windows x64 test build and Clang's integrated assembler")
  endif()
  set_source_files_properties("${abi_obj}" PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
  rb_program(win64-abi "${abi_src}/win64_abi.c" "${layout_src}" "${abi_obj}")
  add_dependencies(win64-abi check-win64-asm)
  target_include_directories(win64-abi PRIVATE "${abi_dir}")
  target_compile_definitions(win64-abi PRIVATE RB_CHECK_ASM_OFFSETS)
  add_test(NAME win64-abi COMMAND win64-abi)
endif()
