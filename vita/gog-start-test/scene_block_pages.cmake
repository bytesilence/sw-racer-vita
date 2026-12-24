# The original translated pages keep their existing branch profiles.
# Compile the hot scene pages separately for the private memory owner.
set(scene_page_source_dir "${CMAKE_CURRENT_BINARY_DIR}/scene-block")
file(MAKE_DIRECTORY "${scene_page_source_dir}")
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/race_tick_cpu.h" scene_header)
string(REPLACE "extern bool race_tick_inline_memory;"
    "extern bool race_tick_inline_memory;\nbool race_scene_dispatch_fast_operands(void);"
    scene_dispatch_header "${scene_header}")
string(REPLACE "&& race_tick_inline_memory)" "&& race_scene_dispatch_fast_operands())"
    scene_dispatch_header "${scene_dispatch_header}")
file(CONFIGURE OUTPUT "${scene_page_source_dir}/race_scene_dispatch_cpu.h" CONTENT "${scene_dispatch_header}" @ONLY)
target_include_directories(vita_gog_start_test PRIVATE "${scene_page_source_dir}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/race_tick_cpu.h")
string(REPLACE "static inline void *race_tick_scalar_address(uint32_t address, size_t bytes)\n{"
    "#include \"race_scene_model.h\"\n\nbool race_scene_checked_operands(void);\n\nstatic inline void *race_tick_scalar_address(uint32_t address, size_t bytes)\n{\n    const RaceSceneScalarBinding *binding = &race_scene_scalar_bindings[race_scene_scalar_slot(address)];\n    void *owned = race_scene_scalar_bound(binding, address, bytes);\n    if (!owned) owned = race_scene_owned_scalar(address, bytes);\n    if (owned) return owned;\n    if (race_scene_checked_operands()) return NULL;"
    scene_header "${scene_header}")
string(REPLACE "if ((bytes == 4 || bytes == 8) && race_tick_inline_memory)"
    "if (bytes == 1 || bytes == 2 || bytes == 4 || bytes == 8)" scene_header "${scene_header}")
set(scene_header_path "${scene_page_source_dir}/race_scene_cpu.h")
file(CONFIGURE OUTPUT "${scene_header_path}" CONTENT "${scene_header}" @ONLY)

set(scene_page_table "#include \"race_tick_cpu.h\"\n")
set(scene_switch "")
set(scene_local_pages "")
foreach(page 420 426 428 429 42a 42b 42c 42d 42e 42f 430 431 432 448 449 44b 44c 44d 44e 44f 450 481 483 484 48a 48b 48c 48d 48e 48f 490 491 492 493 494 49d 49e 49f 4a0)
    set(source "${VITA_GOG_RACE_TICK_DIR}/page_${page}.c")
    if(NOT EXISTS "${source}")
        continue()
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}")
    file(READ "${source}" region)
    string(REPLACE "\"race_tick_cpu.h\"" "\"race_scene_cpu.h\"" region "${region}")
    string(REPLACE "race_tick_page_${page}" "race_scene_page_${page}" region "${region}")
    set(out "${scene_page_source_dir}/scene_page_${page}.c")
    file(CONFIGURE OUTPUT "${out}" CONTENT "${region}" @ONLY)
    list(APPEND scene_local_pages "${out}")
    string(APPEND scene_page_table "bool race_scene_page_${page}(CPU *cpu);\n")
    string(APPEND scene_switch "    case 0x${page}: return race_scene_page_${page}(cpu);\n")
endforeach()
string(APPEND scene_page_table "\nbool race_scene_step(CPU *cpu)\n{\n    switch (cpu->eip >> 12) {\n"
    "${scene_switch}    default: return false;\n    }\n}\n")
set(scene_table_path "${scene_page_source_dir}/scene_table.c")
file(CONFIGURE OUTPUT "${scene_table_path}" CONTENT "${scene_page_table}" @ONLY)
set_source_files_properties(${scene_local_pages} "${scene_table_path}" PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
target_sources(vita_gog_start_test PRIVATE ${scene_local_pages} "${scene_table_path}")
target_compile_definitions(vita_gog_start_test PRIVATE VITA_GOG_SCENE_BLOCK_PAGES=1)
