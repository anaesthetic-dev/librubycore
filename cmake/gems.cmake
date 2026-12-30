# Automatic C-first gem discovery, dependency ordering, optional C-compiled Ruby
# bytecode generation, and static registry emission.
#
# Convention:
#   gems/<name>/<name>.c        Exporting: rb_status rb_gem_<ident>_init(rb_handle_scope *sc)
#   gems/<name>/*.rb            Optional Ruby files compiled by rb_prelude_gen (no external Ruby)
#   gems/<name>/gem.cmake       Optional configuration overriding defaults:
#     RB_GEM_PROFILES           Profiles including this gem (default: standard)
#     RB_GEM_DEPENDS            Other gem names required before this gem
#     RB_GEM_SOURCES            Extra C source paths relative to gems/<name>
#     RB_GEM_RB_SOURCES         Explicit ordered .rb files relative to gems/<name>
#     RB_GEM_REQUIRE_ONLY       ON to load via `require "<name>"` instead of startup
#     RB_GEM_FEATURE            Feature name for `require` (default: <name>)
#     RB_GEM_NO_C_INIT          ON for Ruby-only gems with no rb_gem_<ident>_init
#     RB_GEM_LIBS_UNIX          Extra link libraries on Unix
#     RB_GEM_LIBS_WIN32         Extra link libraries on Windows

function(rb_gem_ident name out_var)
  string(REGEX REPLACE "[^A-Za-z0-9_]" "_" ident "${name}")
  set(${out_var} "${ident}" PARENT_SCOPE)
endfunction()

macro(rb_discover_gems)
  set(RB_GEM_PROFILE "core" CACHE STRING "Built-in gem profile (core, standard, or none)")
  set_property(CACHE RB_GEM_PROFILE PROPERTY STRINGS core standard none)
  set(RB_GEMS "" CACHE STRING "Optional semicolon-separated gem list overriding RB_GEM_PROFILE")

  if(NOT RB_GEM_PROFILE MATCHES "^(core|standard|none)$")
    message(FATAL_ERROR "Invalid RB_GEM_PROFILE='${RB_GEM_PROFILE}' (expected core, standard, or none)")
  endif()

  set(rb_all_gems "")
  file(GLOB rb_gem_dirs CONFIGURE_DEPENDS LIST_DIRECTORIES true "${PROJECT_SOURCE_DIR}/gems/*")
  list(SORT rb_gem_dirs)

  foreach(_gem_dir IN LISTS rb_gem_dirs)
    if(NOT IS_DIRECTORY "${_gem_dir}")
      continue()
    endif()
    get_filename_component(_gem_name "${_gem_dir}" NAME)
    if(_gem_name MATCHES "^\\.")
      continue()
    endif()

    set(RB_GEM_PROFILES standard)
    set(RB_GEM_DEPENDS "")
    set(RB_GEM_SOURCES "")
    set(RB_GEM_RB_SOURCES "")
    set(RB_GEM_REQUIRE_ONLY OFF)
    set(RB_GEM_FEATURE "${_gem_name}")
    set(RB_GEM_NO_C_INIT OFF)
    set(RB_GEM_BUILTIN_PRELUDE OFF)
    set(RB_GEM_LIBS_UNIX "")
    set(RB_GEM_LIBS_WIN32 "")

    if(EXISTS "${_gem_dir}/gem.cmake")
      include("${_gem_dir}/gem.cmake")
    endif()
    if(RB_GEM_BUILTIN_PRELUDE)
      continue()
    endif()

    set(_gem_c_main "${_gem_dir}/${_gem_name}.c")
    set(_gem_c_files "")
    if(EXISTS "${_gem_c_main}")
      list(APPEND _gem_c_files "${_gem_c_main}")
    elseif(NOT RB_GEM_NO_C_INIT)
      message(FATAL_ERROR "Gem '${_gem_name}' is missing ${_gem_name}.c (or set RB_GEM_NO_C_INIT ON)")
    endif()
    foreach(_extra_c IN LISTS RB_GEM_SOURCES)
      list(APPEND _gem_c_files "${_gem_dir}/${_extra_c}")
    endforeach()

    set(_gem_rb_files "")
    if(RB_GEM_RB_SOURCES)
      foreach(_rb_rel IN LISTS RB_GEM_RB_SOURCES)
        list(APPEND _gem_rb_files "${_gem_dir}/${_rb_rel}")
      endforeach()
    else()
      file(GLOB _auto_rb CONFIGURE_DEPENDS "${_gem_dir}/*.rb")
      list(SORT _auto_rb)
      set(_gem_rb_files "${_auto_rb}")
    endif()

    list(APPEND rb_all_gems "${_gem_name}")
    set(_gem_${_gem_name}_dir "${_gem_dir}")
    set(_gem_${_gem_name}_profiles "${RB_GEM_PROFILES}")
    set(_gem_${_gem_name}_depends "${RB_GEM_DEPENDS}")
    set(_gem_${_gem_name}_c "${_gem_c_files}")
    set(_gem_${_gem_name}_rb "${_gem_rb_files}")
    set(_gem_${_gem_name}_require_only "${RB_GEM_REQUIRE_ONLY}")
    set(_gem_${_gem_name}_feature "${RB_GEM_FEATURE}")
    set(_gem_${_gem_name}_no_c_init "${RB_GEM_NO_C_INIT}")
    set(_gem_${_gem_name}_libs_unix "${RB_GEM_LIBS_UNIX}")
    set(_gem_${_gem_name}_libs_win32 "${RB_GEM_LIBS_WIN32}")
  endforeach()

  # Select initial gem set from RB_GEMS or RB_GEM_PROFILE.
  set(_rb_seed_gems "")
  if(RB_GEMS)
    foreach(_g IN LISTS RB_GEMS)
      if(NOT _g IN_LIST rb_all_gems)
        message(FATAL_ERROR "Unknown gem '${_g}' in RB_GEMS (available: ${rb_all_gems})")
      endif()
      list(APPEND _rb_seed_gems "${_g}")
    endforeach()
  elseif(NOT RB_GEM_PROFILE STREQUAL "none")
    foreach(_g IN LISTS rb_all_gems)
      if(RB_GEM_PROFILE IN_LIST _gem_${_g}_profiles)
        list(APPEND _rb_seed_gems "${_g}")
      endif()
    endforeach()
  endif()

  # Close dependencies transitively and sort topologically (DFS post-order).
  set(rb_selected_gems "")
  set(_rb_visiting "")
  set(_rb_visited "")

  function(_rb_visit_gem g)
    if(g IN_LIST _rb_visited)
      return()
    endif()
    if(g IN_LIST _rb_visiting)
      message(FATAL_ERROR "Cyclic gem dependency involving '${g}'")
    endif()
    if(NOT g IN_LIST rb_all_gems)
      message(FATAL_ERROR "Missing gem dependency '${g}'")
    endif()
    list(APPEND _rb_visiting "${g}")
    foreach(_dep IN LISTS _gem_${g}_depends)
      if(NOT _gem_${g}_require_only AND _gem_${_dep}_require_only)
        message(FATAL_ERROR "Startup gem '${g}' cannot depend on REQUIRE_ONLY gem '${_dep}'")
      endif()
      _rb_visit_gem("${_dep}")
    endforeach()
    list(REMOVE_ITEM _rb_visiting "${g}")
    list(APPEND _rb_visited "${g}")
    list(APPEND rb_selected_gems "${g}")
    set(_rb_visiting "${_rb_visiting}" PARENT_SCOPE)
    set(_rb_visited "${_rb_visited}" PARENT_SCOPE)
    set(rb_selected_gems "${rb_selected_gems}" PARENT_SCOPE)
  endfunction()

  foreach(_g IN LISTS _rb_seed_gems)
    _rb_visit_gem("${_g}")
  endforeach()

  # Gather sources, optional C-compiled Ruby bytecode targets, and link libraries.
  set(rb_gem_sources "")
  set(rb_gem_image_deps "")
  set(rb_gem_libs_unix "")
  set(rb_gem_libs_win32 "")
  set(_reg_decls "")
  set(_reg_entries "")

  foreach(_g IN LISTS rb_selected_gems)
    rb_gem_ident("${_g}" _ident)
    list(APPEND rb_gem_sources ${_gem_${_g}_c})
    list(APPEND rb_gem_libs_unix ${_gem_${_g}_libs_unix})
    list(APPEND rb_gem_libs_win32 ${_gem_${_g}_libs_win32})

    set(_init_sym "NULL")
    if(NOT _gem_${_g}_no_c_init)
      set(_init_sym "rb_gem_${_ident}_init")
      string(APPEND _reg_decls "extern rb_status ${_init_sym}(rb_handle_scope *sc);\n")
    endif()

    set(_img_sym "NULL")
    set(_img_size_sym "NULL")
    if(_gem_${_g}_rb)
      set(_gem_snap "${_gem_${_g}_dir}/rb_gem_${_ident}_data.c")
      if(DEFINED rb_gen)
        set(_gem_out_dir "${rb_generated}/gems")
        set(_gem_img_c "${_gem_out_dir}/${_ident}_rb.c")
        set(_gem_stamp "${_gem_out_dir}/${_ident}_rb.stamp")
        list(GET _gem_${_g}_rb 0 _rb_first)
        set(_rb_rest ${_gem_${_g}_rb})
        list(REMOVE_AT _rb_rest 0)
        add_custom_command(OUTPUT "${_gem_stamp}" BYPRODUCTS "${_gem_img_c}"
          COMMAND "${CMAKE_COMMAND}" -E make_directory "${_gem_out_dir}"
          COMMAND "${rb_gen}" --symbol "rb_gem_${_ident}" "${_rb_first}" "${_gem_img_c}" ${_rb_rest}
          COMMAND "${CMAKE_COMMAND}" -E touch "${_gem_stamp}"
          DEPENDS ${rb_gen_dep} ${_gem_${_g}_rb} VERBATIM)
        add_custom_target("rb_gem_${_ident}_data" DEPENDS "${_gem_stamp}")
        list(APPEND rb_gem_image_deps "rb_gem_${_ident}_data")
        list(APPEND rb_gem_sources "${_gem_img_c}")
      elseif(EXISTS "${_gem_snap}")
        list(APPEND rb_gem_sources "${_gem_snap}")
      else()
        message(FATAL_ERROR "Cross-build requires HOST_CC, RB_PRELUDE_TOOL, or checked-in snapshot ${_gem_snap} for gem '${_g}'")
      endif()
      set(_img_sym "rb_gem_${_ident}_image")
      set(_img_size_sym "&rb_gem_${_ident}_image_size")
      string(APPEND _reg_decls "extern const unsigned char ${_img_sym}[];\n")
      string(APPEND _reg_decls "extern const size_t rb_gem_${_ident}_image_size;\n")
    endif()

    if(_gem_${_g}_require_only)
      set(_flag_expr "RB_GEM_REQUIRE")
    else()
      set(_flag_expr "RB_GEM_STARTUP")
    endif()
    string(APPEND _reg_entries
      "    {\"${_gem_${_g}_feature}\", ${_init_sym}, ${_img_sym}, ${_img_size_sym}, ${_flag_expr}},\n")
  endforeach()

  # Write the generated registry only when content changes (preserves no-op builds).
  set(rb_gem_registry "${rb_generated}/rb_gems_registry.c")
  string(CONCAT _reg_text
    "/* Generated by cmake/gems.cmake (profile=${RB_GEM_PROFILE}). */\n"
    "#include \"rb_internal.h\"\n\n"
    "${_reg_decls}\n"
    "const rb_gem_desc rb_builtin_gems[] = {\n"
    "${_reg_entries}"
    "    {NULL, NULL, NULL, NULL, 0}\n"
    "};\n")
  set(_reg_write ON)
  if(EXISTS "${rb_gem_registry}")
    file(READ "${rb_gem_registry}" _reg_prev)
    if(_reg_prev STREQUAL _reg_text)
      set(_reg_write OFF)
    endif()
  endif()
  if(_reg_write)
    file(MAKE_DIRECTORY "${rb_generated}")
    file(WRITE "${rb_gem_registry}" "${_reg_text}")
  endif()
  list(APPEND rb_gem_sources "${rb_gem_registry}")
  list(REMOVE_DUPLICATES rb_gem_libs_unix)
  list(REMOVE_DUPLICATES rb_gem_libs_win32)

  message(STATUS "Ruby Core gems (profile=${RB_GEM_PROFILE}): ${rb_selected_gems}")
endmacro()
