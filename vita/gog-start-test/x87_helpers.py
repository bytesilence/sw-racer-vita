"""Corrects two x87 helpers in copies of the pcrecomp CPU header (11.37, found by tools/difftest-x86-arm).

* fistp (wri16, wri32, wri64) stores the integer indefinite (0x8000, 0x80000000, INT64_MIN) for a value out of range or a NaN.
  The C conversion saturates on ARM and gives 0 for a NaN.
* fcom with an unordered result sets C3, C2 and C0 and clears C1 (0x4500, not 0x4700).

The helpers are inlined into the block translation, which is built with recorded branch profiles
(-Werror=coverage-mismatch). The compiler matches them by the number and the control flow of the functions, so there are macros and
no new function, and on ARM conditional moves in asm: no new basic block or call edge.

    python3 x87_helpers.py HEADER...    corrects the files in place (nothing to do on a corrected file)
"""
from pathlib import Path
import sys

MARK = "/* x87_helpers.py: fistp out of range */"
CONVERSIONS = MARK + """
#if defined(__arm__) && defined(__thumb2__)
/* HI: greater or unordered. Too small a value saturates to INT32_MIN already. */
#define X87_FIST32(v) __extension__({ const double x87_r = nearbyint(v); int32_t x87_i = (int32_t)x87_r; \\
    __asm__("vcmp.f64 %P1, %P2\\n\\tvmrs APSR_nzcv, fpscr\\n\\tit hi\\n\\tmovhi %0, #0x80000000" \\
        : "+r"(x87_i) : "w"(x87_r), "w"(2147483647.0) : "cc"); x87_i; })
#define X87_FIST16(v) __extension__({ const int32_t x87_wide = X87_FIST32(v); int32_t x87_narrow = (int16_t)x87_wide; \\
    __asm__("cmp %0, %1\\n\\tit ne\\n\\tmovne %0, #0x8000" : "+r"(x87_narrow) : "r"(x87_wide) : "cc"); (int16_t)x87_narrow; })
/* PL: |r| not less than 2^63, or unordered (the library does not saturate). -2^63 itself is INT64_MIN anyway. */
#define X87_FIST64(v) __extension__({ const double x87_r = nearbyint(v); int64_t x87_i = (int64_t)x87_r; \\
    __asm__("vcmp.f64 %P1, %P2\\n\\tvmrs APSR_nzcv, fpscr\\n\\titt pl\\n\\tmovpl %Q0, #0\\n\\tmovpl %R0, #0x80000000" \\
        : "+r"(x87_i) : "w"(__builtin_fabs(x87_r)), "w"(9223372036854775808.0) : "cc"); x87_i; })
#else
#define X87_FIST32(v) __extension__({ const double x87_r = nearbyint(v); \\
    x87_r >= -2147483648.0 && x87_r <= 2147483647.0 ? (int32_t)x87_r : INT32_MIN; })
#define X87_FIST16(v) __extension__({ const double x87_r = nearbyint(v); \\
    (int16_t)(x87_r >= -32768.0 && x87_r <= 32767.0 ? (int32_t)x87_r : INT16_MIN); })
#define X87_FIST64(v) __extension__({ const double x87_r = nearbyint(v); \\
    x87_r >= -9223372036854775808.0 && x87_r < 9223372036854775808.0 ? (int64_t)x87_r : INT64_MIN; })
#endif
"""
UNORDERED = ("sw |= 0x4700u;          /* unordered: C3|C2|C0 */", "sw |= 0x4500u;          /* unordered: C3|C2|C0 */")


def correct(cpu):
    if MARK in cpu:
        return cpu
    if cpu.count(UNORDERED[0]) != 1:
        raise ValueError("Unexpected pcrecomp CPU header: fcompare")
    cpu = cpu.replace(*UNORDERED)
    for bits in (16, 32, 64):
        old = f"int{bits}_t i = (int{bits}_t)nearbyint(v);"
        if cpu.count(old) != 1:
            raise ValueError(f"Unexpected pcrecomp CPU header: wri{bits}")
        cpu = cpu.replace(old, f"int{bits}_t i = X87_FIST{bits}(v);")
    first = min(cpu.index(f"wri{bits}(uint32_t a, double v)") for bits in (16, 32, 64))
    line = cpu.rindex("\n", 0, first) + 1
    return cpu[:line] + CONVERSIONS + cpu[line:]


if __name__ == "__main__":
    for name in sys.argv[1:]:
        path = Path(name)
        text = path.read_text()
        corrected = correct(text)
        if corrected != text:
            path.write_text(corrected)
        print(f"x87 helpers {'corrected' if corrected != text else 'already correct'}: {name}")
