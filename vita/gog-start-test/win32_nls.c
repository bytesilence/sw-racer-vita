#include "win32_nls.h"

#include <stdbool.h>
#include <stddef.h>

enum { MAX_TEXT_UNITS = 4096 };

static const uint16_t cp1252_extension[] = {
    0x20ac, 0x0081, 0x201a, 0x0192, 0x201e, 0x2026, 0x2020, 0x2021,
    0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008d, 0x017d, 0x008f,
    0x0090, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
    0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, 0x009d, 0x017e, 0x0178,
};

static bool is_ansi_codepage(uint32_t codepage)
{
    return codepage == 0 || codepage == WIN32_ANSI_CODEPAGE;
}

static uint32_t read_text(uc_engine *uc, uint32_t address, uint32_t count, size_t width, void *buffer)
{
    if (address == 0) {
        return 0;
    }
    if (count <= MAX_TEXT_UNITS) {
        if (count != 0 && uc_mem_read(uc, address, buffer, count * width) == UC_ERR_OK) {
            return count;
        }
        return 0;
    }
    if (count != UINT32_MAX) {
        return 0;
    }
    uint8_t *bytes = buffer;
    for (uint32_t i = 0; i < MAX_TEXT_UNITS; ++i) {
        size_t offset = i * width;
        if (uc_mem_read(uc, (uint64_t)address + offset, bytes + offset, width) != UC_ERR_OK) {
            return 0;
        }
        if (bytes[offset] == 0 && (width == 1 || bytes[offset + 1] == 0)) {
            return i + 1;
        }
    }
    return 0;
}

uint32_t win32_get_cp_info(uc_engine *uc, const uint32_t *args)
{
    // 32-bit MaxCharSize, two default bytes, and twelve lead-byte entries.
    const uint8_t info[20] = {1, 0, 0, 0, '?'};
    return is_ansi_codepage(args[0]) && args[1] != 0
        && uc_mem_write(uc, args[1], info, sizeof(info)) == UC_ERR_OK;
}

uint32_t win32_multibyte_to_wide(uc_engine *uc, const uint32_t *args)
{
    uint8_t input[MAX_TEXT_UNITS];
    uint16_t wide[MAX_TEXT_UNITS];
    if (!is_ansi_codepage(args[0]) || (args[1] & ~UINT32_C(0x09))) {
        return 0;
    }
    uint32_t count = read_text(uc, args[2], args[3], sizeof(input[0]), input);
    if (count == 0 || args[5] == 0) {
        return count;
    }
    if (args[4] == 0 || args[5] < count || args[5] > INT32_MAX) {
        return 0;
    }
    for (uint32_t i = 0; i < count; ++i) {
        unsigned ch = input[i];
        wide[i] = ch >= 0x80 && ch < 0xa0 ? cp1252_extension[ch - 0x80] : (uint16_t)ch;
    }
    return uc_mem_write(uc, args[4], wide, count * sizeof(wide[0])) == UC_ERR_OK ? count : 0;
}

static int encode_cp1252(uint16_t ch)
{
    if (ch < 0x80 || (ch >= 0xa0 && ch <= 0xff)) {
        return ch;
    }
    for (unsigned i = 0; i < sizeof(cp1252_extension) / sizeof(cp1252_extension[0]); ++i) {
        if (ch == cp1252_extension[i]) {
            return 0x80 + (int)i;
        }
    }
    return -1;
}

uint32_t win32_wide_to_multibyte(uc_engine *uc, const uint32_t *args)
{
    uint16_t wide[MAX_TEXT_UNITS];
    uint8_t output[MAX_TEXT_UNITS];
    if (!is_ansi_codepage(args[0]) || (args[1] & ~UINT32_C(0x220))) {
        return 0;
    }
    uint32_t count = read_text(uc, args[2], args[3], sizeof(wide[0]), wide);
    if (count == 0 || (args[5] != 0 && (args[4] == 0 || args[5] < count || args[5] > INT32_MAX))) {
        return 0;
    }
    uint8_t substitute = '?';
    if (args[6] != 0 && uc_mem_read(uc, args[6], &substitute, sizeof(substitute)) != UC_ERR_OK) {
        return 0;
    }
    uint32_t used_default = 0;
    for (uint32_t i = 0; i < count; ++i) {
        int ch = encode_cp1252(wide[i]);
        output[i] = ch < 0 ? substitute : (uint8_t)ch;
        used_default |= ch < 0;
    }
    if ((args[5] != 0 && uc_mem_write(uc, args[4], output, count) != UC_ERR_OK)
        || (args[7] != 0 && uc_mem_write(uc, args[7], &used_default, sizeof(used_default)) != UC_ERR_OK)) {
        return 0;
    }
    return count;
}

static bool between(uint16_t ch, uint16_t first, uint16_t last)
{
    return ch >= first && ch <= last;
}

static uint16_t latin_case(uint16_t ch, bool uppercase)
{
    static const uint16_t pairs[][2] = {
        {0x0153, 0x0152}, {0x0161, 0x0160}, {0x017e, 0x017d}, {0x00ff, 0x0178},
        {0x00b5, 0x039c}, {0x0192, 0x0191},
    };
    for (unsigned i = 0; i < sizeof(pairs) / sizeof(pairs[0]); ++i) {
        if (ch == pairs[i][!uppercase]) {
            return pairs[i][uppercase];
        }
    }
    if (uppercase && (between(ch, 'a', 'z') || between(ch, 0x00e0, 0x00f6) || between(ch, 0x00f8, 0x00fe))) {
        return ch - 0x20;
    }
    if (!uppercase && (between(ch, 'A', 'Z') || between(ch, 0x00c0, 0x00d6) || between(ch, 0x00d8, 0x00de))) {
        return ch + 0x20;
    }
    return ch;
}

uint32_t win32_map_string(uc_engine *uc, const uint32_t *args)
{
    enum { LCMAP_LOWERCASE = 0x100, LCMAP_UPPERCASE = 0x200 };
    uint16_t wide[MAX_TEXT_UNITS];
    if (args[1] != LCMAP_LOWERCASE && args[1] != LCMAP_UPPERCASE) {
        return 0;
    }
    uint32_t count = read_text(uc, args[2], args[3], sizeof(wide[0]), wide);
    if (count == 0 || args[5] == 0) {
        return count;
    }
    if (args[4] == 0 || args[5] < count || args[5] > INT32_MAX) {
        return 0;
    }
    for (uint32_t i = 0; i < count; ++i) {
        wide[i] = latin_case(wide[i], args[1] == LCMAP_UPPERCASE);
    }
    return uc_mem_write(uc, args[4], wide, count * sizeof(wide[0])) == UC_ERR_OK ? count : 0;
}

static uint16_t character_type(uint16_t ch)
{
    enum {
        C1_UPPER = 1, C1_LOWER = 2, C1_DIGIT = 4, C1_SPACE = 8, C1_PUNCT = 0x10,
        C1_CNTRL = 0x20, C1_BLANK = 0x40, C1_XDIGIT = 0x80, C1_ALPHA = 0x100, C1_DEFINED = 0x200,
    };
    uint16_t type = C1_DEFINED;
    if (latin_case(ch, false) != ch) {
        type |= C1_UPPER | C1_ALPHA;
    }
    if (latin_case(ch, true) != ch || ch == 0x00df) {
        type |= C1_LOWER | C1_ALPHA;
    }
    if (ch == 0x00aa || ch == 0x00ba || ch == 0x02c6 || ch == 0x02dc) {
        type |= C1_ALPHA;
    }
    if (between(ch, '0', '9')) {
        type |= C1_DIGIT;
    }
    if ((type & C1_DIGIT) || between(ch, 'a', 'f') || between(ch, 'A', 'F')) {
        type |= C1_XDIGIT;
    }
    if (ch < 0x20 || between(ch, 0x7f, 0x9f)) {
        type |= C1_CNTRL;
    }
    if (ch == ' ' || ch == 0xa0 || ch == '\t') {
        type |= C1_BLANK;
    }
    if ((type & C1_BLANK) || between(ch, '\n', '\r')) {
        type |= C1_SPACE;
    }
    if (between(ch, '!', '/') || between(ch, ':', '@') || between(ch, '[', '`')
        || between(ch, '{', '~') || between(ch, 0x2013, 0x2026)
        || ch == 0x2030 || ch == 0x2039 || ch == 0x203a) {
        type |= C1_PUNCT;
    }
    return type;
}

uint32_t win32_get_string_type(uc_engine *uc, const uint32_t *args)
{
    uint16_t wide[MAX_TEXT_UNITS];
    if (args[0] != 1 || args[3] == 0) {
        return 0;
    }
    uint32_t count = read_text(uc, args[1], args[2], sizeof(wide[0]), wide);
    for (uint32_t i = 0; i < count; ++i) {
        wide[i] = character_type(wide[i]);
    }
    return count != 0 && uc_mem_write(uc, args[3], wide, count * sizeof(wide[0])) == UC_ERR_OK;
}
