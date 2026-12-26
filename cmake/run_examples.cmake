cmake_minimum_required(VERSION 3.22)
set(cases
  arguments.rb       42   array_store.rb      42   binding.rb          41
  block_redo.rb      42   collections.rb      11   control_hash.rb     42
  control_splats.rb  42   control_values.rb   42   cross_redo.rb       42
  default_chain.rb   42   duplicate_names.rb  42   enumerator.rb       42
  fiber.rb           13   fixed_block.rb      42   float.rb            42
  for_loop.rb        42   hash.rb             42   hash_defaults.rb    42
  hash_iteration.rb  42   hash_rehash.rb      42   hash_structure.rb   42
  head_rest.rb       42   integer.rb          42   keywords.rb         42
  lambda.rb          42   loops.rb            42   middle_rest.rb      42
  modifier_loop.rb   42   multi_rest.rb       42   object_model.rb     42
  optional_head.rb   42   optional_only.rb    42   posttest_loop.rb    42
  prelude.rb         42   protected.rb        42   rescue.rb           42
  rest_post.rb       42   trailing_comma.rb   42   two_defaults.rb     42
  wide_optional.rb   42   wide_post.rb        42)
set(dir "${SOURCE_DIR}/examples")
while(cases)
  list(POP_FRONT cases name expected)
  list(APPEND manifest "${name}")
  set(program "${dir}/${name}")
  if(DEFINED RUBYC)
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/compiled-examples")
    set(program "${CMAKE_CURRENT_BINARY_DIR}/compiled-examples/${name}c")
    execute_process(COMMAND "${RUBYC}" compile "${dir}/${name}" -o "${program}"
      COMMAND_ERROR_IS_FATAL ANY TIMEOUT 60)
  endif()
  execute_process(COMMAND "${RUBY_CORE}" "${program}" RESULT_VARIABLE rc
    OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 60)
  string(REPLACE "\r\n" "\n" out "${out}")
  if(NOT rc STREQUAL "0" OR NOT out STREQUAL "${expected}\n" OR NOT err STREQUAL "")
    message(FATAL_ERROR "${name}: exit=${rc}, expected '${expected}\\n', stdout=[${out}], stderr=[${err}]")
  endif()
endwhile()
file(GLOB actual RELATIVE "${dir}" "${dir}/*.rb")
list(SORT manifest)
if(NOT manifest STREQUAL actual)
  message(FATAL_ERROR "Example manifest differs from directory: ${manifest} vs ${actual}")
endif()
list(LENGTH manifest count)
message(STATUS "All ${count} examples passed")
