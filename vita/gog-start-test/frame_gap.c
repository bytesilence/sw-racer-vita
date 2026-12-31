#include "frame_gap.h"

#include "race_native.h"
#include "race_tick.h"
#include "race_tick_cpu.h"
#include "race_view_serial.h"
#include "unicorn_ledger.h"
#include "win32_audio.h"

#include <inttypes.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/threadmgr.h>
#include <string.h>

// Addresses without leading zeros: a literal 0x004xxxxx would turn them into special addresses of the translations
// (generate_native_functions.py special_addresses).
enum {
    VIEW_END = 0x445a1f, OPAQUE_RETURN = 0x48dd2d, ALPHA_RETURN = 0x48ddbe, LISTS_END = 0x423723, FLIP_RETURN = 0x489aee, PRELUDE_END = 0x4235a6, TICK_END = 0x445a05,
    CODE_LOW = 0x401000, CODE_HIGH = 0x4ac000, HOST_LOW = 0x50000000,
    SURFACE_BLT = 0x50002628, SURFACE_FLIP = 0x50002658,
    CLEAR_WANTED = 0x50b588, NETWORK_GAME = 0x4d5e00,
};
// 200000 steps are far beyond a picture. A message loop without pictures (the game lost the focus) goes back to the emulator.
enum { HOOKS = 160, STEP_LIMIT = 200000, REPORT_PICTURES = 1024, HANDBACK_SITES = 24, CAMERA_CHECKS = 64 };

// ---- hooks -------------------------------------------------------------------
// Every UC_HOOK_CODE of the program, in the order of installation: at one address the emulator calls them in this order, and none
// after one that stopped it. The gap calls the same functions at the same addresses.
typedef struct {
    uc_engine *uc;
    uc_hook handle;
    uc_cb_hookcode_t callback;  // NULL: removed
    void *user;
    uint64_t begin, end;
} Hook;
static Hook hooks[HOOKS];
static unsigned hook_count, hooks_dropped, hooks_mapped;
static uint8_t hooked_code[(CODE_HIGH - CODE_LOW + 7) / 8];
// Marker frame-gap-trace: the addresses at which a hook or a host call ran between the regions of a race picture. 11.43: also the time of
// each, and of each step of the gap at the address where it began (a block, a translation or its next part after a call). Every time
// holds one reading of the clock, about 2 us (timer_ns of race_native_summary).
enum { TRACE_SITES = 512, TRACE_REGISTERS = 1 };  // 1: handing the registers to the hooks and back
static struct {
    uint32_t address;
    unsigned calls, from_gap;
    uint64_t us;
} trace_sites[TRACE_SITES];
static int trace_marker = -1;
static bool tracing, counting;

static uc_engine *guest;
static FILE *report;
static bool in_callback, stop_requested, active;

__typeof__(uc_hook_add) __real_uc_hook_add, __wrap_uc_hook_add;
__typeof__(uc_hook_del) __real_uc_hook_del, __wrap_uc_hook_del;
__typeof__(uc_emu_stop) __real_uc_emu_stop, __wrap_uc_emu_stop;

static uint64_t site_clock(void)
{
    return counting ? sceKernelGetSystemTimeWide() : 0;
}

// began: site_clock() before the call; 0 for a call that is not timed.
static void count_site(uint32_t address, bool from_gap, uint64_t began)
{
    if (!counting) return;
    const uint64_t us = began ? sceKernelGetSystemTimeWide() - began : 0;
    for (unsigned i = 0, at = (address >> 2) % TRACE_SITES; i < TRACE_SITES; ++i, at = (at + 1) % TRACE_SITES) {
        if (trace_sites[at].calls && trace_sites[at].address != address) continue;
        trace_sites[at].address = address;
        ++trace_sites[at].calls;
        trace_sites[at].from_gap += from_gap;
        trace_sites[at].us += us;
        return;
    }
}

static void count_hook(uc_engine *uc, uint64_t address, uint32_t size, void *user)
{
    const Hook *hook = user;
    const uint64_t began = site_clock();
    unicorn_ledger_hook(true);
    hook->callback(uc, address, size, hook->user);
    unicorn_ledger_hook(false);
    count_site((uint32_t)address, false, began);
}

uc_err __wrap_uc_hook_add(uc_engine *uc, uc_hook *hh, int type, void *callback, void *user, uint64_t begin, uint64_t end, ...)
{
    if (trace_marker < 0) {
        trace_marker = sceIoRemove("ux0:/data/SW_RACER/frame-gap-trace.txt") >= 0;
        tracing = trace_marker;
    }
    if (type != UC_HOOK_CODE) return __real_uc_hook_add(uc, hh, type, callback, user, begin, end);
    if (hook_count == HOOKS) {
        ++hooks_dropped;  // the gap stays off (frame_gap_open)
        return __real_uc_hook_add(uc, hh, type, callback, user, begin, end);
    }
    Hook *hook = &hooks[hook_count];
    *hook = (Hook){.uc = uc, .callback = (uc_cb_hookcode_t)callback, .user = user, .begin = begin, .end = end};
    const uc_err result = tracing || unicorn_ledger_marked() ? __real_uc_hook_add(uc, hh, type, (void *)count_hook, hook, begin, end)
        : __real_uc_hook_add(uc, hh, type, callback, user, begin, end);
    if (result == UC_ERR_OK) {
        hook->handle = *hh;
        ++hook_count;
    }
    return result;
}

uc_err __wrap_uc_hook_del(uc_engine *uc, uc_hook hh)
{
    for (unsigned i = 0; i < hook_count; ++i)
        if (hooks[i].uc == uc && hooks[i].handle == hh) hooks[i].callback = NULL;
    return __real_uc_hook_del(uc, hh);
}

// A hook called from the gap stops the gap; the emulator is not running then. Hooks never start the emulator themselves: call_guest runs
// from execute_guest_range_inner, after the stop.
uc_err __wrap_uc_emu_stop(uc_engine *uc)
{
    if (!in_callback || uc != guest) return __real_uc_emu_stop(uc);
    stop_requested = true;
    return UC_ERR_OK;
}

// True for the address of a removed hook as well: run_hooks finds none there.
static bool hooked(uint32_t pc)
{
    for (; hooks_mapped < hook_count; ++hooks_mapped) {
        const Hook *hook = &hooks[hooks_mapped];
        if (hook->uc != guest) continue;
        const uint64_t from = hook->begin > CODE_LOW ? hook->begin : CODE_LOW;
        for (uint64_t at = from; at <= hook->end && at < CODE_HIGH; ++at)
            hooked_code[(at - CODE_LOW) >> 3] |= (uint8_t)(1u << ((at - CODE_LOW) & 7));
    }
    const uint32_t offset = pc - CODE_LOW;
    return offset < CODE_HIGH - CODE_LOW ? hooked_code[offset >> 3] >> (offset & 7) & 1 : pc >= HOST_LOW;
}

// ---- state -------------------------------------------------------------------
// 11.44: also in the 3D menus, where the game thread draws the picture itself: the functions around the two face lists (rdCache_Flush
// 0x48dce0, 0x48dd80) run as blocks, and the gap goes on behind each list. Marker frame-gap-menu-off: menus with the emulator.
typedef enum { MODE_RACE, MODE_MENU, MODES } Mode;
static const char *const mode_names[MODES] = {"race", "menu"};
typedef enum { PIECE_SOUND, PIECE_CAMERA, PIECE_FLIP, PIECES } Piece;
static const char *const piece_names[PIECES] = {"sound", "camera", "flip"};
static const char *const piece_markers[PIECES] = {"ux0:/data/SW_RACER/frame-gap-sound-off.txt",
    "ux0:/data/SW_RACER/frame-gap-camera-off.txt", "ux0:/data/SW_RACER/frame-gap-flip-off.txt"};
static bool piece_on[MODES][PIECES];
static Mode mode;
typedef struct {
    unsigned pictures, runs[PIECES], stops, handbacks, handbacks_lost, refused, waiting, stale, restarts, host_direct, host_hooked;
    unsigned camera_checked, camera_failed, camera_missed, camera_unchecked;
    uint64_t steps, us[PIECES];
} Stats;
static Stats mode_stats[MODES];
#define stats mode_stats[mode]
typedef enum { BACK_CODE, BACK_REGION, BACK_HOOK, BACK_HOST, BACK_LIMIT, BACK_KEY, BACK_REASONS } BackReason;
static const char *const back_names[BACK_REASONS] = {"no_translation", "region_not_taken", "emulator_hook", "host_code", "step_limit",
    "debug_key"};
static struct {
    uint32_t start, pc;
    BackReason reason;
    Mode mode;
    unsigned count;
} handback_sites[HANDBACK_SITES];

// The entries of the regions and of the outer lists: their hook stops the gap. If it does not (the picture is drawn on CPU1, the
// tick runs on the emulator), the emulator takes over here; the gap never runs the code of a region.
static bool region_entry(uint32_t pc)
{
    switch (pc) {
        case 0x48dce0: case 0x48dd80:
            return mode == MODE_RACE;
        case 0x423592: case 0x445991: case 0x483cb0: case 0x48df30: case 0x44db70: case 0x426660: case 0x415020: case 0x45b290:
            return true;
        default:
            return false;
    }
}

// Written with leading zeros on purpose: the generator makes it a special address, translations leave to the loop at its call. The block
// page runs the function, because a hook in its middle (on_race_voice) queues the file for the audio thread instead of reading it here.
enum { LOAD_SOUND = 0x00422ac0 };

// 11.43: swrMain_ProcessDebugKeys, a special address for the same reason. Its translation runs only while none of its keys is down: what
// they start (levels, menus, files) never ran translated. The port knows no such key but Left Ctrl (Select, win32_input.c), which does
// nothing alone. tools/auswertung/bildrahmen-pruefen.py compares the list with the EXE.
// Without Left Ctrl as well (every normal picture) the function only asks for its keys and clears two flags: debug_keys_idle.
enum { DEBUG_KEYS = 0x004104f0, KEY_STATE = 0x50e868, KEYS = 256, DEBUG_KEY_HELD = 0x4d79ec, DEBUG_KEYS_FIRST = 0x4b5c40,
    LEFT_CTRL = 0x1d, LAST_KEY = 0x46 };
static const uint8_t debug_keys[] = {0x05, 0x10, 0x14, 0x15, 0x17, 0x21, 0x23, 0x24, 0x25, 0x26, 0x2a, 0x2e, 0x31, 0x32, 0x36, 0x37, 0x38,
    0x3a, 0x3b, 0x3c, 0x3d, 0x3e, 0x3f, 0x40, 0x41, 0x44, 0x46, 0x57, 0x58, 0x9d, 0xb8, 0xc7};

// swrSound_RegisterSound: its hooks step over an instruction by its size, which only the emulator knows.
static bool emulator_hook(uint32_t pc)
{
    return pc >= 0x422973 && pc <= 0x422a78;
}

static int piece_of(uint32_t start)
{
    switch (start) {
        case VIEW_END: return PIECE_SOUND;
        case PRELUDE_END: case TICK_END: return PIECE_CAMERA;
        case LISTS_END: case FLIP_RETURN: return PIECE_FLIP;
        case OPAQUE_RETURN: case ALPHA_RETURN: return mode == MODE_MENU ? PIECE_FLIP : -1;
        default: return -1;
    }
}

bool frame_gap_running(void)
{
    return active;
}

void frame_gap_open(uc_engine *uc, FILE *log)
{
    guest = uc;
    report = log;
    const bool off = sceIoRemove("ux0:/data/SW_RACER/frame-gap-off.txt") >= 0;
    unsigned own = 0;
    for (unsigned i = 0; i < hook_count; ++i) own += hooks[i].uc == uc;
    const bool menu = sceIoRemove("ux0:/data/SW_RACER/frame-gap-menu-off.txt") < 0;
    for (unsigned i = 0; i < PIECES; ++i) {
        piece_on[MODE_RACE][i] = sceIoRemove(piece_markers[i]) < 0 && !off && !hooks_dropped;
        piece_on[MODE_MENU][i] = menu && piece_on[MODE_RACE][i];
    }
    const bool *const on = piece_on[MODE_RACE];
    fprintf(log, "frame_gap=%s sound=%u camera=%u flip=%u menu=%u hooks=%u dropped=%u trace=%u\n", off ? "off" : "on", on[PIECE_SOUND],
        on[PIECE_CAMERA], on[PIECE_FLIP], menu && !off, own, hooks_dropped, tracing);
}

// ---- camera check ------------------------------------------------------------
// The camera functions compute with doubles instead of the emulator's 80-bit registers. In the first pictures the emulator runs the
// piece from the end of the tick to the clearing of the picture first; then everything it wrote is taken back and the gap runs it.
// A difference switches the camera piece off for the session.
enum { CHECK_RANGES = 8, CHECK_BYTES = 0x880 + 0x400 };
static struct {
    uint32_t address, bytes;
} check_range[CHECK_RANGES];
static unsigned check_ranges;
static uint8_t check_before[CHECK_BYTES], check_reference[CHECK_BYTES];
static uint32_t check_registers[8];
static uc_context *check_context;
static bool camera_pending;
static const int check_register_ids[8] = {UC_X86_REG_EAX, UC_X86_REG_ECX, UC_X86_REG_EDX, UC_X86_REG_EBX, UC_X86_REG_ESP,
    UC_X86_REG_EBP, UC_X86_REG_ESI, UC_X86_REG_EDI};

static bool read_word(uint32_t address, uint32_t *value)
{
    return uc_mem_read(guest, address, value, sizeof(*value)) == UC_ERR_OK;
}

static bool copy_ranges(uint8_t *bytes, bool write)
{
    for (unsigned i = 0; i < check_ranges; bytes += check_range[i++].bytes) {
        const uc_err result = write ? uc_mem_write(guest, check_range[i].address, bytes, check_range[i].bytes)
            : uc_mem_read(guest, check_range[i].address, bytes, check_range[i].bytes);
        if (result != UC_ERR_OK) return false;
    }
    return true;
}

static bool find_ranges(uint32_t stack)
{
    enum { CAMERA = 0xdf7f2c, FRUSTUM = 0x48 };
    uint32_t camera, frustum;
    if (!read_word(CAMERA, &camera) || !camera || !read_word(camera + FRUSTUM, &frustum) || !frustum) return false;
    // Everything 0x48fd10, 0x490060, 0x48db60 and 0x41b7f0 write besides the stack, and the stack above the call of Blt.
    const struct { uint32_t address, bytes; } wanted[] = {{camera, 0x880}, {frustum, 0xc0}, {0xecc430, 0x60}, {0xdf7f00, 0x40},
        {0xdeb0e0, 0x20}, {0x4e9ea0, 0x20}, {stack - 0x100, 0x180}};
    check_ranges = 0;
    unsigned total = 0;
    for (unsigned i = 0; i < sizeof(wanted) / sizeof(*wanted); ++i) {
        total += wanted[i].bytes;
        if (total > CHECK_BYTES) return false;
        check_range[check_ranges].address = wanted[i].address;
        check_range[check_ranges++].bytes = wanted[i].bytes;
    }
    return true;
}

// The reference. False: the emulator did not come to the clearing of the picture; what it did stands (*stopped).
static bool camera_reference(uint32_t start, bool *stopped)
{
    uint32_t stack, mode, clear = 0, network = 1, pc = 0;
    *stopped = false;
    // Mode 1 (si) is the tick of the frame; its caller goes on with the camera. In a network game 0x41b7f0 receives packets here: once.
    if (!read_word(CLEAR_WANTED, &clear) || !clear || !read_word(NETWORK_GAME, &network) || network
        || uc_reg_read(guest, UC_X86_REG_ESI, &mode) != UC_ERR_OK || (mode & 0xffff) != 1
        || uc_reg_read(guest, UC_X86_REG_ESP, &stack) != UC_ERR_OK || !find_ranges(stack)
        || (!check_context && uc_context_alloc(guest, &check_context) != UC_ERR_OK)
        || race_view_guest_invalidate(guest, SURFACE_BLT - 1, SURFACE_BLT + 1) != UC_ERR_OK
        || uc_context_save(guest, check_context) != UC_ERR_OK || !copy_ranges(check_before, false)) return true;
    // Blocks translated before may run across the stop address, and blocks translated now hold the stop: as race_tick_bridge does it, from
    // the byte before, because a block that only stops has no length. 11.41 called uc_ctl_remove_cache with 32 bit numbers: it takes 64 bit
    // ones as variable arguments, so on the Vita it removed nothing and the reference ran on over Blt to the occlusion test.
    unicorn_ledger_begin(LEDGER_CHECK, 0, start);
    const uc_err ran = race_view_guest_execute(guest, start, SURFACE_BLT, 0);
    unicorn_ledger_end();
    race_view_guest_invalidate(guest, SURFACE_BLT - 1, SURFACE_BLT + 1);
    if (ran != UC_ERR_OK || uc_reg_read(guest, UC_X86_REG_EIP, &pc) != UC_ERR_OK || pc != SURFACE_BLT) {
        fprintf(report, "frame_gap_camera_check error=reference mode=%s pc=%08" PRIx32 " result=%d\n", mode_names[mode], pc, (int)ran);
        stats.camera_checked = CAMERA_CHECKS;
        stats.camera_failed = 1;
        piece_on[mode][PIECE_CAMERA] = false;
        *stopped = true;
        return false;
    }
    void *values[8];
    for (unsigned i = 0; i < 8; ++i) values[i] = &check_registers[i];
    const bool taken = uc_reg_read_batch(guest, (int *)check_register_ids, values, 8) == UC_ERR_OK && copy_ranges(check_reference, false);
    if (!copy_ranges(check_before, true) || uc_context_restore(guest, check_context) != UC_ERR_OK) return false;
    camera_pending = taken;
    return true;
}

// At the call of Blt in the gap.
static void camera_compare(const CPU *c)
{
    static uint8_t now[CHECK_BYTES];
    camera_pending = false;
    ++stats.camera_checked;
    const uint32_t registers[8] = {c->eax, c->ecx, c->edx, c->ebx, c->esp, c->ebp, c->esi, c->edi};
    unsigned different = 0;
    for (unsigned i = 0; i < 8; ++i) {
        if (registers[i] == check_registers[i]) continue;
        if (different++ < 4)
            fprintf(report, "frame_gap_camera_difference register=%u gap=%08" PRIx32 " emulator=%08" PRIx32 "\n", i, registers[i],
                check_registers[i]);
    }
    if (!copy_ranges(now, false)) return;
    unsigned at = 0;
    for (unsigned i = 0; i < check_ranges; at += check_range[i++].bytes) {
        for (unsigned word = 0; word < check_range[i].bytes; word += 4) {
            const uint32_t address = check_range[i].address + word;
            // Below the stack pointer both leave different remains of their calls.
            if (i == check_ranges - 1 && address < c->esp) continue;
            if (!memcmp(now + at + word, check_reference + at + word, 4)) continue;
            uint32_t values[2];
            memcpy(values, now + at + word, 4);
            memcpy(values + 1, check_reference + at + word, 4);
            if (different++ < 4)
                fprintf(report, "frame_gap_camera_difference address=%08" PRIx32 " gap=%08" PRIx32 " emulator=%08" PRIx32 "\n", address,
                    values[0], values[1]);
        }
    }
    if (different) {
        ++stats.camera_failed;
        piece_on[mode][PIECE_CAMERA] = false;
    }
    if (different || stats.camera_checked == CAMERA_CHECKS)
        fprintf(report, "frame_gap_camera_check=%s mode=%s pictures=%u differences=%u\n", different ? "FAIL" : "PASS", mode_names[mode],
            stats.camera_checked, different);
}

// The gap ended before the clearing of the picture. Not for ever, the reference costs a second run.
static void camera_not_reached(void)
{
    if (!camera_pending) return;
    camera_pending = false;
    if (++stats.camera_missed < CAMERA_CHECKS) return;
    fprintf(report, "frame_gap_camera_check=NOT_REACHED mode=%s pictures=%u\n", mode_names[mode], stats.camera_checked);
    stats.camera_checked = CAMERA_CHECKS;
    piece_on[mode][PIECE_CAMERA] = false;
}

// ---- the loop ----------------------------------------------------------------
typedef enum { LOOP_FAILED = -1, LOOP_STOPPED, LOOP_BACK, LOOP_RESTART } LoopResult;
typedef struct {
    CPU *c;
    RaceTickDraw draw;
    void *user;
    uint32_t start;
} Loop;

// The emulator calls the hooks at this address again. Those that let the game go on there only count or read (stop_for_tick,
// hud_frame_enter, on_race_voice); old menu texts are taken out by the first call only (menu_text_outdated).
static LoopResult hand_back(const Loop *loop, BackReason reason)
{
    ++stats.handbacks;
    stats.refused += reason == BACK_REGION;
    unsigned i = 0;
    while (i < HANDBACK_SITES && handback_sites[i].count && (handback_sites[i].pc != loop->c->eip
        || handback_sites[i].start != loop->start || handback_sites[i].reason != reason || handback_sites[i].mode != mode)) ++i;
    if (i == HANDBACK_SITES) {
        ++stats.handbacks_lost;
        return LOOP_BACK;
    }
    handback_sites[i].pc = loop->c->eip;
    handback_sites[i].start = loop->start;
    handback_sites[i].reason = reason;
    handback_sites[i].mode = mode;
    if (++handback_sites[i].count == 1)
        fprintf(report, "frame_gap_handback mode=%s start=%08" PRIx32 " pc=%08" PRIx32 " reason=%s picture=%u\n", mode_names[mode],
            loop->start, loop->c->eip, back_names[reason], stats.pictures);
    return LOOP_BACK;
}

// The hooks at the current address. True: go on at c->eip, with the registers they left. False: *result.
static bool run_hooks(const Loop *loop, LoopResult *result)
{
    CPU *const c = loop->c;
    const uint32_t pc = c->eip;
    race_tick_gap_code(false);
    race_tick_gap_at(pc);
    uint64_t began = site_clock();
    if (!race_tick_gap_to_engine(pc)) {
        *result = LOOP_FAILED;
        return false;
    }
    count_site(TRACE_REGISTERS, true, began);
    stop_requested = false;
    in_callback = true;
    for (unsigned i = 0; i < hook_count && !stop_requested; ++i) {
        const Hook *hook = &hooks[i];
        if (!hook->callback || hook->uc != guest || pc < hook->begin || pc > hook->end) continue;
        began = site_clock();
        hook->callback(guest, pc, 0, hook->user);
        count_site(pc, true, began);
    }
    in_callback = false;
    if (stop_requested) {
        ++stats.stops;
        *result = LOOP_STOPPED;
        return false;
    }
    began = site_clock();
    if (!race_tick_gap_from_engine()) {
        *result = LOOP_FAILED;
        return false;
    }
    count_site(TRACE_REGISTERS, true, began);
    race_tick_gap_code(true);
    return true;
}

// A call into the host (0x5xxxxxxx). True: go on.
static bool run_host(const Loop *loop, LoopResult *result)
{
    CPU *const c = loop->c;
    const uint32_t pc = c->eip;
    if (camera_pending && pc == SURFACE_BLT) camera_compare(c);
    const bool audio = pc >= WIN32_AUDIO_THUNKS && pc < WIN32_AUDIO_THUNKS_END;
    // A call to the surfaces fetches the picture of CPU2 first (on_com_method_body): with its hook until that is done.
    if (audio || (race_tick_direct_host(pc) && !race_tick_scene_tail_running())) {
        uint32_t value;
        unsigned bytes;
        race_tick_gap_at(pc);
        const uint64_t began = site_clock();
        if (loop->draw(guest, loop->user, pc, c->esp, &value, &bytes)) {
            c->eax = value;
            race_tick_ret(c, bytes);
            count_site(pc, true, began);
            ++stats.host_direct;
            return true;
        }
    }
    if (!run_hooks(loop, result)) return false;
    ++stats.host_hooked;
    if (c->eip != pc) return true;
    // The stub behind the hook: ret or ret n.
    uint8_t code[3];
    if (uc_mem_read(guest, pc, code, sizeof(code)) != UC_ERR_OK || (code[0] != 0xc2 && code[0] != 0xc3)) {
        *result = hand_back(loop, BACK_HOST);
        return false;
    }
    race_tick_ret(c, code[0] == 0xc3 ? 0 : code[1] | (uint32_t)code[2] << 8);
    if (pc == SURFACE_FLIP) {
        // The end of the picture changed the switches of the paths: a new start with a new look at them.
        *result = LOOP_RESTART;
        return false;
    }
    return true;
}

typedef enum { KEYS_IDLE, KEYS_CTRL, KEYS_DOWN } DebugKeys;
static DebugKeys debug_key_state(void)
{
    const uint32_t *const keys = race_tick_mapped_read(KEY_STATE, KEYS * sizeof(*keys));
    const uint32_t *const held = race_tick_mapped_read(DEBUG_KEY_HELD, sizeof(*held));
    if (!keys || !held || *held) return KEYS_DOWN;
    for (unsigned i = 0; i < sizeof(debug_keys); ++i) if (keys[debug_keys[i]]) return KEYS_DOWN;
    return keys[LEFT_CTRL] ? KEYS_CTRL : KEYS_IDLE;
}

// swrMain_ProcessDebugKeys without a key: the whole effect, checked against the original by tools/auswertung/bildrahmen-pruefen.py. The
// words below the stack pointer are what its frame and its last call leave behind, so the memory stays the same word for word.
static void debug_keys_idle(CPU *c)
{
    enum { LAMP = 0xe35a98, LAST_RETURN = 0x410f05 };
    const uint32_t zero = 0;
    uint32_t left[9] = {9, LAST_RETURN, LAST_KEY, 0, c->edi, c->esi, c->ebp, c->ebx};
    race_tick_read(LAMP, &left[8], sizeof(left[8]));
    race_tick_write(c->esp - 0x44, left, sizeof(left));
    race_tick_write(DEBUG_KEYS_FIRST, &zero, sizeof(zero));
    race_tick_write(DEBUG_KEY_HELD, &zero, sizeof(zero));
    c->eax = 0;
    c->ecx = LAST_KEY;
    race_tick_ret(c, 0);
}

static int run_loop(void *data)
{
    const Loop *const loop = data;
    CPU *const c = loop->c;
    LoopResult result = LOOP_FAILED;
    unsigned steps = 0;
    for (; steps < STEP_LIMIT; ++steps) {
        const uint32_t pc = c->eip;
        if (pc >= HOST_LOW) {
            if (!run_host(loop, &result)) break;
            continue;
        }
        // A translation waiting for this return address goes on first. It leaves here once more, then the hooks run.
        if (hooked(pc) && !race_tick_gap_due()) {
            if (emulator_hook(pc)) {
                result = hand_back(loop, BACK_HOOK);
                break;
            }
            if (!run_hooks(loop, &result)) break;
            if (c->eip != pc) continue;
        }
        if (region_entry(pc)) {
            result = hand_back(loop, BACK_REGION);
            break;
        }
        const uint64_t began = site_clock();
        if (pc == DEBUG_KEYS) {
            const DebugKeys keys = debug_key_state();
            if (keys == KEYS_DOWN) {
                result = hand_back(loop, BACK_KEY);
                break;
            }
            if (keys == KEYS_IDLE) {
                debug_keys_idle(c);
                count_site(pc, true, began);
                continue;
            }
        }
        if (!race_tick_gap_step()) {
            result = hand_back(loop, BACK_CODE);
            break;
        }
        count_site(pc, true, began);
    }
    stats.steps += steps;
    if (steps == STEP_LIMIT) result = hand_back(loop, BACK_LIMIT);
    return result;
}

static FrameGapResult run_piece(uint32_t *next, Piece piece, RaceTickDraw draw, void *user, bool *again)
{
    *again = false;
    if (!race_tick_gap_begin(*next, mode == MODE_MENU)) {
        ++stats.stale;
        camera_not_reached();
        return FRAME_GAP_NONE;
    }
    static Loop loop;
    loop = (Loop){.c = race_tick_gap_cpu(), .draw = draw, .user = user, .start = *next};
    const uint64_t began = sceKernelGetSystemTimeWide();
    const uint32_t outside = race_tick_outside_phase(RACE_OUTSIDE_GAP);
    active = true;
    const int ended = race_tick_gap_guarded(run_loop, &loop);
    active = in_callback = false;
    camera_not_reached();
    race_tick_outside_phase(outside);
    stats.us[piece] += sceKernelGetSystemTimeWide() - began;
    ++stats.runs[piece];
    race_tick_gap_code(false);
    // A translation still waits for a call: the emulator finishes it, its frame is complete on the stack of the game.
    if (race_native_fiber_depth()) {
        ++stats.waiting;
        if (ended == LOOP_FAILED) race_native_fibers_reset();
        else race_native_fibers_drop();
    }
    if (ended == LOOP_FAILED) return FRAME_GAP_FAILED;
    if (ended == LOOP_STOPPED) return FRAME_GAP_STOPPED;
    *next = loop.c->eip;
    if (!race_tick_gap_to_engine(*next)) return FRAME_GAP_FAILED;
    *again = ended == LOOP_RESTART;
    stats.restarts += *again;
    return FRAME_GAP_NONE;
}

FrameGapResult frame_gap_run(uc_engine *uc, uint32_t *next, const bool *racing, RaceTickDraw draw, void *user)
{
    if (uc != guest || hooks_dropped) return FRAME_GAP_NONE;
    for (;;) {
        mode = *racing ? MODE_RACE : MODE_MENU;
        const int piece = piece_of(*next);
        if (piece < 0) return FRAME_GAP_NONE;
        const bool allowed = mode == MODE_RACE ? race_tick_gap_allowed() : piece_on[MODE_MENU][piece] && race_tick_gap_menu_allowed();
        if (*next == VIEW_END) {
            counting = tracing && allowed && mode == MODE_RACE;
            stats.pictures += allowed;
            if (allowed && stats.pictures % REPORT_PICTURES == 0) frame_gap_report();
        }
        if (!allowed || !piece_on[mode][piece]) return FRAME_GAP_NONE;
        if (*next == TICK_END && stats.camera_checked < CAMERA_CHECKS) {
            bool stopped;
            const bool counted = counting;
            counting = false;  // the gap runs the same hooks once more
            const bool taken = camera_reference(*next, &stopped);
            counting = counted;
            if (!taken) return stopped ? FRAME_GAP_STOPPED : FRAME_GAP_FAILED;
            // A menu picture that cannot be compared (it is not cleared) keeps the emulator for this piece until the checks are done.
            if (mode == MODE_MENU && !camera_pending) {
                ++stats.camera_unchecked;
                return FRAME_GAP_NONE;
            }
        }
        bool again;
        const FrameGapResult result = run_piece(next, piece, draw, user, &again);
        if (!again) return result;
    }
}

static void report_mode(void)
{
    if (!stats.pictures) return;
    fprintf(report, "frame_gap%s pictures=%u sound=%u camera=%u flip=%u stops=%u restarts=%u handbacks=%u refused=%u waiting=%u stale=%u"
        " steps=%" PRIu64 " host_direct=%u host_hooked=%u camera_checked=%u camera_failed=%u camera_unchecked=%u hooks=%u dropped=%u",
        mode == MODE_MENU ? "_menu" : "", stats.pictures, stats.runs[PIECE_SOUND], stats.runs[PIECE_CAMERA], stats.runs[PIECE_FLIP],
        stats.stops, stats.restarts, stats.handbacks, stats.refused, stats.waiting, stats.stale, stats.steps, stats.host_direct,
        stats.host_hooked, stats.camera_checked, stats.camera_failed, stats.camera_unchecked, hook_count, hooks_dropped);
    for (unsigned i = 0; i < PIECES; ++i)
        fprintf(report, " %s_us=%.0f", piece_names[i], (double)stats.us[i] / stats.pictures);
    fputc('\n', report);
}

void frame_gap_report(void)
{
    if (!report) return;
    const Mode before = mode;
    for (unsigned i = 0; i < MODES; ++i) {
        mode = (Mode)i;
        report_mode();
    }
    mode = before;
    for (unsigned i = 0; i < HANDBACK_SITES && handback_sites[i].count; ++i)
        fprintf(report, "frame_gap_handbacks mode=%s start=%08" PRIx32 " pc=%08" PRIx32 " reason=%s count=%u\n",
            mode_names[handback_sites[i].mode], handback_sites[i].start, handback_sites[i].pc, back_names[handback_sites[i].reason],
            handback_sites[i].count);
    for (unsigned i = 0; tracing && i < TRACE_SITES; ++i) {
        const uint32_t address = trace_sites[i].address;
        if (!trace_sites[i].calls) continue;
        fprintf(report, "frame_gap_site address=%08" PRIx32 " calls=%u per_picture=%.3f from_gap=%u us=%.2f", address, trace_sites[i].calls,
            (double)trace_sites[i].calls / mode_stats[MODE_RACE].pictures, trace_sites[i].from_gap,
            (double)trace_sites[i].us / mode_stats[MODE_RACE].pictures);
        if (address >= WIN32_AUDIO_THUNKS && address < WIN32_AUDIO_THUNKS_END)
            fprintf(report, " audio=%s slot=%u", (const char *const[]){"device", "listener", "source"}[(address - WIN32_AUDIO_THUNKS) / 640],
                (unsigned)(address - WIN32_AUDIO_THUNKS) / 8 % 80);
        fputc('\n', report);
    }
}
