set(X86EMU_SOURCE "" CACHE PATH "Path to libx86emu 3.5")

add_library(x86emu STATIC
    "${X86EMU_SOURCE}/api.c"
    "${X86EMU_SOURCE}/decode.c"
    "${X86EMU_SOURCE}/mem.c"
    "${X86EMU_SOURCE}/ops.c"
    "${X86EMU_SOURCE}/ops2.c"
    "${X86EMU_SOURCE}/prim_ops.c"
)
target_include_directories(x86emu SYSTEM PUBLIC "${X86EMU_SOURCE}/include")
target_compile_options(x86emu PRIVATE -include "${CMAKE_CURRENT_LIST_DIR}/no-port-io.h")
