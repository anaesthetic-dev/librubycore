set(rb_sources rb_state rb_gc rb_frame rb_number rb_float rb_compile rb_code rb_vm rb_args
    rb_object rb_dispatch rb_core rb_keys rb_hash rb_fiber rb_enumerator rb_api
    rb_mixins rb_image rb_ivar rb_gems rb_load rb_thread)
get_filename_component(rb_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
list(TRANSFORM rb_sources PREPEND "${rb_root}/src/")
list(TRANSFORM rb_sources APPEND ".c")

function(rb_flags target)
  set_target_properties(${target} PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS YES)
  if(CMAKE_C_COMPILER_ID STREQUAL "MSVC" OR CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    target_compile_options(${target} PRIVATE /W4 /WX /O2)
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra -Werror -O2)
  endif()
  if(MSVC OR CMAKE_C_SIMULATE_ID STREQUAL "MSVC")
    target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
  endif()
  if(RB_ENABLE_ASAN)
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC" OR CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
      target_compile_options(${target} PRIVATE /fsanitize=address)
    else()
      target_compile_options(${target} PRIVATE -fsanitize=address -fno-omit-frame-pointer)
      target_link_options(${target} PUBLIC -fsanitize=address)
    endif()
    get_target_property(kind ${target} TYPE)
    if(kind STREQUAL "EXECUTABLE" AND WIN32 AND CMAKE_C_COMPILER_ID STREQUAL "Clang"
        AND CMAKE_C_SIMULATE_ID STREQUAL "MSVC")
      execute_process(COMMAND "${CMAKE_C_COMPILER}" -print-resource-dir
        OUTPUT_VARIABLE resource_dir OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
      find_file(RB_ASAN_DLL clang_rt.asan_dynamic-x86_64.dll PATHS "${resource_dir}/lib/windows"
        "${resource_dir}/lib/x86_64-pc-windows-msvc" NO_DEFAULT_PATH REQUIRED)
      add_custom_command(TARGET ${target} POST_BUILD COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${RB_ASAN_DLL}" "$<TARGET_FILE_DIR:${target}>" VERBATIM)
    endif()
  endif()
endfunction()
