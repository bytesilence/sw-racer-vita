"""Translate selected GOG functions as whole C functions for the native fast path.

The instruction semantics come unchanged from the lifter the race tick already
uses (pcrecomp lift32_cpu). Only the structure differs:

* one C function per x86 function, internal jumps as goto, direct calls as C calls;
* registers, flags and the x87 values the function pushes live in locals;
* memory goes through a page table instead of range checks and diagnostics.

A function is accepted if its own instructions translate, it is no host bridge
and flags are dead at entry and after each call. Everything else hands over to
the old dispatcher at run time (native_runtime.h NX_OLD_CALL / NX_LEAVE):

* calls to rejected functions and to functions whose entry the dispatcher
  treats specially run on the old path; the translation resumes at the return
  address. An indirect call runs a translated target without special entry
  directly (NX_ICALL), any other target on the old path;
* at an address the dispatcher treats specially inside the function (and at
  calls whose return address is such an address, at tail calls to the old path
  and at indirect jumps) the old path runs the rest of the function; the
  translation resumes in the native caller.

A function with a special entry address is entered by the dispatcher after its
handling of that address, never directly from race_tick_call.
"""

import collections
import os
import re
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import generate_race_tick as tick  # noqa: E402
import x87_helpers  # noqa: E402

# Tick candidates from the 08.15 tick-sampled profile (Ando and Boonta, frames 65-128).
TICK_ROOTS = {
    0x00444BF0: "swrModel_CollideNodeRecursiveRay",
    0x00444910: "swrModel_CollideMeshNodeRay",
    0x004439F0: "swrModel_MeshIterateOverCollisionFaces",
    0x00450E70: "swrEvent_FindNearestObjects",
    0x00480170: "swrSpline_CollectNearbyPoints",
    0x0042F8C0: "rdVector_Len3",
    0x0042F9F0: "rdVector_Cross3",
    0x0042FA80: "rdVector_Scale3Add3",
    0x0044BB10: "rdMatrix_Copy44",
    0x00480670: "stdMath_Sqrt",
    0x0042F3E0: "stdMath_ArcSin",
    0x0042F380: "stdMath_SinCos",
    0x0042F9B0: "rdVector_Normalize3Acc",
    0x0042FA50: "rdVector_Scale3",
    0x0042FB70: "rdMatrix_Multiply44",
    0x00481BE0: "swrModel_SetupFaceNormal",
    0x00477C30: "swrRace_UpdateTurn2",
    0x0044E5A0: "swrRace_GetProfileRecordVec3_Maybe",
    0x00431150: "rdMatrix_BuildFromVectorAngle44",
    0x00431640: "swrModel_NodeSetTransform",
    0x00431A50: "swrModel_NodeModifyFlags",
    0x0047F8E0: "swrRace_AdvanceSplineCursor",
    0x0046AF20: "swrRace_AutopilotSteer",
    0x004A1920: "stdlib_internal13",
    0x00478D80: "swrRace_IntegrateMotion",
    0x00478A70: "swrRace_ApplyTraction",
    0x004774F0: "swrRace_ApplyGravity",
    0x00476390: "swrRace_ComputeTiltAngles",
    0x00426330: "swrModel_AnimationUpdateTime",
    0x00470AE0: "swrRace_PoddAnimateEngines",
    0x00471760: "swrRace_PoddAnimateVariousThings",
    0x00481C30: "swrModel_DeformPoddConnectionMesh",
    0x004440E0: "swrModel_CollideNodeRecursive",
}

# Whole call trees of the frame, scene and HUD entries are explored as well.
# Every accepted function in them becomes a native entry.
EXPLORE_ROOTS = {
    0x00445980: "swrMain_RunFrame (tick region)",
    # 11.40: reached only through the element table; about 9 bridges of 0.22 ms in every picture of the main menu (mouse and key messages).
    0x00415CA0: "swrUI_ButtonProc (menu callback)",
    # 11.40: what the main loop does between the regions (frame gap): debug keys, camera, clipping frustum.
    0x004104F0: "swrMain_ProcessDebugKeys (frame gap)",
    0x0048FD10: "rdCamera_UpdateProject (frame gap)",
    0x00490060: "rdCamera_Update (frame gap)",
    0x0048DB60: "rdCache_AdvanceFrame (frame gap)",
    0x0044DB70: "rdModel_BuildAndDrawScene (scene region)",
    0x00483CB0: "swrPlayerHUD_RenderAllViewports (HUD region)",
    # 09.41: the frame prelude before the tick (race_tick.c MENU_PRELUDE region, now also in the race).
    0x00404DD0: "swrControl_ProcessInputs (prelude region)",
    0x0041C1D0: "swrMain_UpdateNetworkTick (prelude region)",
    0x00408220: "swrSprite_DisplayCursor (prelude region)",
    0x00415400: "swrUI_ProcessMouse (prelude region)",
    # 10.29: reached only through pointers. The load islands (race_tick.c RACE_REGION_LOAD) spend their time in them, the first picture
    # of a menu page as well.
    0x0047EA20: "swrSpline_BakeSampleTrackMesh (callback of swrSpline_ForEachSample)",
    0x0047ECE0: "swrSpline_ValidateSampleTrackMesh (callback of swrSpline_ForEachSample)",
    0x0048D7E0: "daAlloc (host services)",
    0x0048D9A0: "daFree (host services)",
    # 11.37 (main list step 3): file calls of the loaders, called through the host service table, and the page and element callbacks
    # of the menus (one Unicorn bridge per call, 0.2-5.6 ms each).
    0x0048C5F0: "stdFileOpen (host services)",
    0x0048C610: "stdFileClose (host services)",
    0x0048C620: "stdFileRead (host services)",
    # 11.44: once per TGA picture (load island) and at some sounds (gap between the regions); fseek itself is translated.
    0x0048C6C0: "stdFseek (host services)",
    0x0048BEA0: "stdHashtbl_CalculateHash (callback of the hash tables)",
    0x00401000: "swrUI_Menu_Main (page callback)",
    0x004191F0: "swrUI_Menu_MpSelectVehicle (page callback)",
    0x00419390: "swrUI_Menu_MpSelectPlanet (page callback)",
    0x004194C0: "swrUI_Menu_MpPage83 (page callback)",
    0x00419570: "swrUI_Menu_MpPage84 (page callback)",
    0x00419620: "swrUI_Menu_MpPage88 (page callback)",
    0x00419700: "swrUI_Menu_MpPage85 (page callback)",
    0x00415B80: "swrUI_LabelProc (element callback)",
    0x00416130: "swrUI_ListProc (element callback)",
}

# Object event handlers (08.56). The game calls them only through the static
# object type table at [0x4BFEC0] (a null-terminated list of type records):
# swrEvent_CallAllF0-F3 call *(type + 0x14 .. 0x20) for every object,
# swrEvent_DispatchSubEvents and swrEvent_AllocObj the one at +0x24. As
# indirect call targets they are outside the direct call closure; translated
# callers reach them through NX_ICALL.
EVENT_TYPE_LIST = 0x004BFEC0
EVENT_HANDLER_SLOTS = (0x14, 0x18, 0x1C, 0x20, 0x24)

# Dispatcher addresses whose special handling only exists to run the same
# original semantics faster, to verify them or to measure them. Running the
# whole function natively replaces that handling; the shadow check compares the
# result with the old path. Each entry was checked in the named source.
REVIEWED_SPECIAL = {
    0x00444BF0: "INITIAL_GUEST_RAY, diagnostic counter in the emulator (race_drive.c, marker race-initial-checks)",
    0x004439F0: "COLLISION_TICK_ENTRY, native collision with the same result (collision_live.c)",
    0x0042F8C0: "VECTOR_LENGTH trial, marker only",
    0x0042F400: "menu quad range bound, not a dispatch address (menu_quad.c)",
    0x00442720: "FACE_INDEXED, compared with the callback slot by collision_live.c",
    0x00442C30: "FACE_SEQUENTIAL, compared with the callback slot by collision_live.c",
    0x00443AB8: "Unicorn reference hook of collision_live.c (not the lifted path)",
    0x00443AED: "Unicorn reference hook of collision_live.c (not the lifted path)",
    0x00443B21: "Unicorn reference hook of collision_live.c (not the lifted path)",
    0x00443BBE: "Unicorn reference hook of collision_live.c (not the lifted path)",
    0x00443BEA: "Unicorn reference hook of collision_live.c (not the lifted path)",
    0x00443C15: "Unicorn reference hook of collision_live.c (not the lifted path)",
    0x00444BA7: "CALL_MODEL_RAY of collision_live.c, same semantics",
    0x0044ACB0: "tick_cost profiling site (race_tick.c)",
    0x0046AF20: "tick_cost profiling site (race_tick.c)",
    0x00471760: "tick_cost profiling site (race_tick.c)",
    0x00481C30: "tick_cost and measure_connection profiling (race_tick.c)",
    0x004816B0: "RNG trace diagnostic; private view operands use the view hooks",
    0x00481C17: "POD_NORMAL, native surface normal with the same result (race_tick.c)",
    0x0048EB60: "POD_NORMAL target, same semantics (race_tick.c)",
    0x00481DC0: "POD_DEFORM_COPY, same semantics; natives stay off while the scene records deformation",
    0x00481E42: "POD_DEFORM_COPY end, see 0x00481DC0",
    0x00492440: "model_light_pc, only used inside run_mesh_setup (race_tick.c)",
    0x0044ED80: "spline fast path with the same result (spline_matrix_live.c, race_drive.c checks)",
    0x0044EEA6: "spline fast path return (spline_matrix_live.c)",
    0x00480170: "HUD_SPLINE_SAMPLE, the same points from minimap_points.c (race_tick.c run_minimap_points)",
}

# CPU2 only (point 11, 09.80): the scene functions run through instead of handing the rest of the function to the old path at every
# address the dispatcher knows. Each address was checked in race_tick.c run_region_body_inner. The C side switches this off
# (race_worker_direct) while a marker uses one of the idle addresses. Same source text for all variants, see NX_SITE_PLAIN and
# NX_SITE_HOOK in native_runtime.h: the game thread and the shadow run behave as before.
#
# Nothing happens here in a normal race (measurements, traces, verification of scene branches, record packets, HUD experiments).
WORKER_PLAIN = {
    # rdModel_AddNodeToScene: branch targets and returns of run_scene_branch, node trace
    0x0044D88C, 0x0044D8A9, 0x0044D8BA, 0x0044D8CB, 0x0044DAC0, 0x0044DAD4,
    # rdModel_AddMeshGroupToScene: returns read by world_cull.c, record packets, race_scene_world_mesh.c, mesh profile, targets
    0x0044CA5C, 0x0044CBD4, 0x0044CC17, 0x0044CD48, 0x0044CDC1, 0x0044CE37, 0x0044CE79, 0x0044CE9B,
    # rdModel3_DrawHNode: record packets. rdModel3_DrawMesh: targets, face list stream, cached inverse of run_mesh_setup
    0x0048F1D8, 0x0048F1F7, 0x0048F20B, 0x0048F27A, 0x0048F2BC, 0x0048F2F0, 0x0048F2FD, 0x0048F6D8,
    0x0042DDDF, 0x0042ED5E,  # 2D quads and glyphs of menu_quad.c, captured HUD text
    # Function entries: mesh group timing, flat normals of a captured scene, light and matrix ranges of mesh_transform.c, HUD
    0x0044CA00, 0x00433680, 0x00492B70, 0x00493190, 0x00493200, 0x00493270, 0x00492680, 0x0048F180,
    0x00428030, 0x0042D990, 0x004329C0, 0x004285D0, 0x00445690,
    # 10.70, rdCache_SendFaceListToHardware: end of the packer (run_list_kernel continues there), return of std3D_DrawRenderList
    # (gog_start.c boonta_count_world_draw only reads it on the stack); rdCache_AddToTextureCache: return of the texture touch
    # (queue_scene_texture_touch only compares it)
    0x0048E461, 0x0048E47A, 0x0048E613,
    # 10.70, std3D_DrawRenderList: return of DrawIndexedPrimitive (gog_start.c boonta_count_world_draw only reads it on the stack)
    0x0048A3B8,
}
# race_worker_site runs the C of the dispatcher; it may continue at one of these addresses of the same function.
WORKER_SITES = {
    0x0044D87D: (0x0044D88C, 0x0044DAC0), 0x0044D8D1: (0x0044D88C, 0x0044DAC0),
    0x0044CA6D: (0x0044CE9B,), 0x0044CAF7: (0x0044CBD4,), 0x0044CC23: (0x0044CE79,),
    0x0048F2A4: (0x0048F2BC, 0x0048F5F1, 0x0048F6D8), 0x0048F2D8: (0x0048F2F0,), 0x0048F5F1: (0x0048F6D8,),
    0x0042848A: (),
}
# race_worker_enter runs before the function and may replace it.
# 10.66: rdModel3Mesh_ApplyMaterialToAllFaces and rdModel3Mesh_ApplySwrModelColors (native helpers of the marker
# race-scene-native-world-mesh, native_world_mesh_step); before, rdModel_AddMeshGroupToScene finished on the old path after them.
# 10.67: swrText_DrawString (native helper of the HUD text markers, native_hud_text_step); RenderString finished on the old path.
# 10.70: std3D_UpdateFrameCount (texture touch of rdCache_AddToTextureCache, queue_scene_texture_touch).
# 11.46: rdLight_CalcVertexIntensities (0x00490550) and again 0x00432B80: C with the same result (vertex_light.c).
WORKER_ENTRIES = {0x0044D7C0, 0x0044C510, 0x0048F210, 0x00432580, 0x00432B80, 0x00490550, 0x0042E150, 0x0048ACE0}
# 10.70: CPU2 only. At these addresses race_worker_site runs the C of the dispatcher in place of the code up to one of the named
# addresses; that code is not translated, without the C the old path runs the rest of the function. rdCache_SendFaceListToHardware:
# the face list packer (run_list_kernel, or the original packer in lifted blocks against owned arrays); before, the whole function
# ran in lifted blocks on CPU2 (Scrapper's Run 10.65: ≈ 1.1 ms per picture, Boonta Training ≈ 0.6 ms).
WORKER_STOPS = {0x0048E027: (0x0048E461,)}
# 11.42: files the translations are compiled in, for the game thread and for CPU2, see write_parts.
PARTS, WORKER_PARTS, COPY_INSTRUCTIONS = 6, 2, 12
# 11.51: CPU2 only, compiled into every caller instead of called: functions of at most this many instructions that call nothing and
# never hand over, and the settings of a scene node (apply, undo). rdModel_AddNodeToScene, the most expensive translation of CPU2
# (1.5 ms per picture on Spice Mine Run, 11.48), calls eight of them per node with one child; each call stores the registers in g and
# loads them again on both sides.
WORKER_INLINE_INSTRUCTIONS = 16
WORKER_INLINE = {0x0044C440, 0x0044C4C0}
GAME_CHANGES = (
    # Opponents on the minimap red instead of yellow: green 255 -> 0 for dot type 2 (0x0044ff30).
    (0x0044FF30, "push32(c, 0xFFu); /* 0045004f push 0xff */", "push32(c, 0x0u); /* 0045004f push 0 (port: red opponents) */"),
    # 11.59: the base colour of a mesh right after its conversion in the pass that does not draw, as at its first draw (0x0044ce26 to
    # 0x0044ce37); see nx_base_colors in native_runtime.h. Nothing below 0x0044d181 reads eax, ecx, edx or the flags before writing them.
    (0x0044CEB0, "wr32((c->edi + 0x00000030u), c->esi); /* 0044d181 mov dword ptr [edi + 0x30], esi */",
     "wr32((c->edi + 0x00000030u), c->esi); /* 0044d181 mov dword ptr [edi + 0x30], esi */\n"
     "    if (nx_base_colors(rd8(c->esi + 0x88u))) { /* port: rdModel3Mesh_ApplySwrModelColors(converted, model mesh) */\n"
     "        push32(c, c->edi); push32(c, c->esi); push32(c, 0x0044D184u); NX_CALL(00432B80);\n"
     "        c->esp += 8;\n"
     "    }"),
)
# 11.40: what CPU2 starts from: HUD (all viewports), scene, face lists. Their call trees and WORKER_ENTRIES make up its variant.
WORKER_ROOTS = {0x00483CB0, 0x0044DB70, 0x0048DCE0, 0x0048DD80, 0x0048DF30}
YIELDING = ("NX_LEAVE(", "NX_OLD_CALL(", "NX_ICALL(", "NX_SITE_PLAIN(", "NX_SITE_HOOK(", "NX_SITE_CALL(", "NX_DIRECT_CALL(",
            "NX_SITE_ICALL(")

# Function pointer slots the game only ever sets to a few known functions. The
# generator checks that every reference to a slot in the code is either the
# call through it or a store of one of these immediates; at run time any other
# value stops the native call.
# Functions the old dispatcher runs as hand-written C (with the same result).
# Native calls go through race_native_bridge (race_tick.c), which runs that C
# under the dispatcher's conditions and falls back to the translation; shadow
# runs always use the translation. As entries they stay with the dispatcher.
BRIDGED = {
    0x004439F0: "MeshIterateOverCollisionFaces: collision_live.c collision_tick_prepare/apply",
    0x0044ED80: "swrSpline_EvaluateToMatrix: spline_matrix_live.c spline_matrix_recompiled",
    0x00444BF0: "swrModel_CollideNodeRecursiveRay: tree_walk.c",
    0x004440E0: "swrModel_CollideNodeRecursive: tree_walk.c",
}

# 11.38: written by hand, the translator has no backward string scan (std; repne scasb). Same registers and stack writes as the original.
# strrchr: called for every model and sprite the loader opens; it was the most frequent hand-over of the loader (841 per workshop visit).
# stdMath_fround (11.40): floor on a float through two fldcw (rounding down at 0xec8c82, back to the game's word at 0xec8c80). It runs in
# every picture through stdMath_FastTan (camera) and in stdMath_SinCosFast. The rounding comes from the word in memory, as there.
# Per function: the instruction the translator stops at, and the body.
HAND_C = {
    0x0048C8F0: ("fldcw", """    push32(c, c->ebp);
    push32(c, c->ecx);
    const double value = rdf32(c->esp + 12u);
    const unsigned rounding = rd16(0xEC8C82u) >> 10 & 3u;
    wrf32(c->esp, rounding == 1 ? floor(value) : rounding == 2 ? ceil(value) : rounding == 3 ? trunc(value) : nearbyint(value));
    fpush(c, rdf32(c->esp));
    c->esp += 4;
    c->ebp = pop32(c);
    c->esp += 4; goto nx_exit;"""),
    0x004A0F80: ("std", """    push32(c, c->ebp);
    push32(c, c->edi);
    const uint32_t text = rd32(c->esp + 12u);
    const uint8_t wanted = rd8(c->esp + 16u);
    uint32_t left = 0;
    while (rd8(text + left)) { NX_LOOP(0x004A0F80u); ++left; }
    ++left; /* characters with the terminating zero; the search runs backwards from it */
    while (left && rd8(text + left - 1u) != wanted) { NX_LOOP(0x004A0F80u); --left; }
    c->eax = left ? text + left - 1u : 0u;
    c->ecx = left ? left - 1u : 0u;
    c->edi = pop32(c);
    c->ebp = pop32(c);
    c->esp += 4; goto nx_exit;"""),
}

# 11.37: called by the menu callbacks only on a page change, a dialog or in the network menus. They stay on the old path (NX_OLD_CALL):
# with everything below them they would add 2.5 % to the translated code, and the build is close to the memory limit of Docker.
RARE = {
    0x0040C4E0: "swrConfig_RefreshPlayerListMenu_Maybe",
    0x004049E0: "sithMessage_CloseGame",
    0x00404760: "sithMulti_InitializeConnection",
    0x00404A20: "sithMulti_CreatePlayerFromConfig",
    0x004145B0: "swrUI_ShowConfirmDialog",
    0x004146C0: "swrUI_NewDialog",
    0x0041C570: "sithMulti_CloseGame",
    0x0041C5C0: "swrMultiplayer_CreateSession",
    0x00420830: "swrMultiplayer_Initialize",
    0x004208C0: "swrMultiplayer_Shutdown",
    0x00484140: "stdFileUtil_NewFind",
    0x004841E0: "stdFileUtil_DisposeFind",
    0x00484220: "stdFileUtil_FindNext",
}

CALL_SLOTS = {
    0x00E985AC: (0x00443560, 0x00442720),  # indexed collision face callback
    0x00E98E20: (0x004437C0, 0x00442C30),  # sequential collision face callback
}

# 11.45: rep movs and rep stos page by page (native_runtime.h nx_rep_copy, nx_rep_fill). Until 11.44 every element looked up its page.
# The block pages keep the loops: their recorded branch profile depends on them.
REP_TEXT = {
    f"while (c->ecx) {{ wr{8 * size}(c->edi, rd{8 * size}(c->esi)); c->esi += {size}; c->edi += {size}; c->ecx--; }}": f"NX_REP_MOVS({size});"
    for size in (1, 2, 4)
} | {
    f"while (c->ecx) {{ wr{8 * size}(c->edi, {value}); c->edi += {size}; c->ecx--; }}": f"NX_REP_STOS({size});"
    for size, value in ((1, "R8L(c->eax)"), (2, "R16(c->eax)"), (4, "c->eax"))
}

CODE_LOW, CODE_HIGH = 0x00401000, 0x004AB800
NX_ENTRY_SITE, NX_MAY_YIELD = 1, 2  # race_native.h RACE_NATIVE_ENTRY_SITE / _MAY_YIELD
FLAG_NAMES = ("CF", "PF", "AF", "ZF", "SF", "OF")
EXCLUDED_OPS = {"int3", "int", "hlt", "ud2", "std", "fldcw", "fnclex", "fclex", "finit", "fninit",
                "fxsave", "fxrstor", "fnsave", "frstor", "cpuid", "rdtsc", "iret", "iretd", "retf"}
REJECT_MARKS = ("TODO", "abort(", "atomic_", "(uintptr_t)", " ignored", "unimplemented", "unsupported",
                "int64_t _n=", "dispatch_jmp", "_ct)")
CALL_TEXT = re.compile(r"^push32\(c, 0x([0-9A-F]{8})u\); dispatch\(c, 0x([0-9A-F]{8})u\);$")
TAIL_TEXT = re.compile(r"dispatch\(c, 0x([0-9A-F]{8})u\); return;")
RET_TEXT = re.compile(r"^c->esp \+= (\d+); return;$")


class Function:
    def __init__(self, entry):
        self.entry = entry
        self.insns = {}
        self.calls = set()
        self.tails = set()
        self.problems = []
        self.callers = set()
        self.jumptables = {}
        self.slot_calls = {}
        self.sites = set()            # special addresses inside: the old path takes over
        self.entry_site = False       # special entry: entered by the dispatcher only
        self.indirect_calls = set()
        self.indirect_jumps = set()
        self.stops = set()            # WORKER_STOPS inside: not translated


def symbol_names(symbols):
    names = {}
    for header in symbols.rglob("*.h"):
        text = header.read_text(errors="replace")
        for name, address in re.findall(r"#define\s+(\w+)_ADDR\s*\(?\s*(0x[0-9a-fA-F]+)", text):
            names.setdefault(int(address, 16), name)
    return names


def event_handlers(sections):
    """Handler addresses of the static object type table (EVENT_TYPE_LIST)."""
    def word(address):
        for low, data, _ in sections:
            if low <= address and address + 4 <= low + len(data):
                return struct.unpack_from("<I", data, address - low)[0]
        raise ValueError(f"event table word {address:08x} outside the image data")
    handlers = {}
    types = word(EVENT_TYPE_LIST)
    for index in range(64):
        record = word(types + 4 * index)
        if not record:
            return handlers
        tag = struct.pack("<I", word(record))[::-1].decode("ascii", "replace")
        for slot in EVENT_HANDLER_SLOTS:
            target = word(record + slot)
            if target and not CODE_LOW <= target < CODE_HIGH:
                raise ValueError(f"event handler {target:08x} of {tag} outside the code")
            if target:
                handlers.setdefault(target, f"{tag}+0x{slot:02X}")
    raise ValueError("event type list not terminated")


def special_addresses(sources):
    found = collections.defaultdict(set)
    for source in sources:
        for match in re.finditer(r"\b0x00?(4[0-9a-fA-F]{5})\b", source.read_text(errors="replace")):
            address = int(match[1], 16)
            if CODE_LOW <= address < CODE_HIGH:
                found[address].add(source.name)
    return found


# 11.40: jump tables whose bound the search below does not see: an index from the stack (stdMath_SinCosFast, stdMath_FastTan), from a byte table without
# its compare in the same straight run (swrSound_ResolveSfxId), or compared with a register (swrObjHang_SetupScreenScene, ebx = 4).
# Until 11.39 each of them handed over to the old path. Address of the jump: number of entries.
KNOWN_JUMP_TABLES = {0x0048C9FD: 4, 0x0048CE03: 4, 0x00427272: 3, 0x004596E3: 5}


class Program:
    def __init__(self, exe, checkout, names, specials, lifted):
        sys.path.insert(0, str(checkout / "tools/lift"))
        from capstone import x86 as cx
        from lift32_cpu import Lifter
        self.cx = cx
        self.sections = tick.pe_sections(exe)
        self.low, self.code, _ = next(s for s in self.sections if s[2] & 0x20000000)
        self.high = self.low + len(self.code)
        self.lifter = Lifter(None, self.high)
        self.lifter.func_start, self.lifter.func_end = self.low, self.high
        self.lifter.jumptables = {}
        self.names = names
        self.specials = specials
        self.lifted = lifted
        self.decoded = {}
        self.entries = set(names) | self.linear_call_targets()
        self.check_call_slots()

    def check_call_slots(self):
        for slot, targets in CALL_SLOTS.items():
            pattern = struct.pack("<I", slot)
            start = 0
            while (found := self.code.find(pattern, start)) >= 0:
                start = found + 1
                prefix = self.code[found - 2:found]
                if prefix == b"\xff\x15":
                    continue
                if prefix == b"\xc7\x05":
                    value, = struct.unpack_from("<I", self.code, found + 4)
                    if value in targets:
                        continue
                raise ValueError(f"call slot {slot:08x} used at {self.low + found:08x} in an unknown way")

    def decode(self, address):
        if address not in self.decoded:
            offset = address - self.low
            self.decoded[address] = next(self.lifter.md.disasm(self.code[offset:offset + 15], address, count=1), None)
        return self.decoded[address]

    def linear_call_targets(self):
        targets = set()
        for i in range(len(self.code) - 5):
            if self.code[i] == 0xE8:
                rel, = struct.unpack_from("<i", self.code, i + 1)
                target = self.low + i + 5 + rel
                if self.low <= target < self.high:
                    targets.add(target)
        return targets

    def call_sites(self, target):
        if not hasattr(self, "site_index"):
            self.site_index = collections.defaultdict(list)
            for i in range(len(self.code) - 5):
                if self.code[i] == 0xE8:
                    rel, = struct.unpack_from("<i", self.code, i + 1)
                    self.site_index[self.low + i + 5 + rel].append(self.low + i)
        sites = []
        for site in self.site_index.get(target, ()):
            ins = self.decode(site)
            if ins is not None and ins.mnemonic == "call" and ins.size == 5:
                sites.append(site)
        return sites

    REGISTER_FAMILY = {
        "eax": {"eax", "ax", "al", "ah"}, "ecx": {"ecx", "cx", "cl", "ch"},
        "edx": {"edx", "dx", "dl", "dh"}, "ebx": {"ebx", "bx", "bl", "bh"},
        "esi": {"esi", "si"}, "edi": {"edi", "di"}, "ebp": {"ebp", "bp"},
    }

    def jump_table(self, history, ins):
        """Targets of `jmp [index*4 + table]` bounded by `cmp index, n` and `ja`."""
        cx = self.cx
        operand = ins.operands[0]
        if operand.type != cx.X86_OP_MEM or operand.mem.scale != 4 or operand.mem.base != 0 \
                or operand.mem.segment != 0 or not operand.mem.index:
            return None
        if ins.address in KNOWN_JUMP_TABLES:
            offset = (operand.mem.disp & 0xFFFFFFFF) - self.low
            count = KNOWN_JUMP_TABLES[ins.address]
            words = struct.unpack_from(f"<{count + 1}I", self.code, offset)
            near = [abs(word - ins.address) < 0x2000 for word in words]
            if not all(near[:count]) or near[count]:
                raise ValueError(f"jump table at {ins.address:08x} is not {count} entries long")
            return list(words[:count])
        index = ins.reg_name(operand.mem.index)
        family = self.REGISTER_FAMILY.get(index)
        if family is None:
            return None
        seen_ja = False
        byte_table = None
        window = history[-9:-1]
        for position in range(len(window) - 1, -1, -1):
            address = window[position]
            prior = self.decode(address)
            op = prior.mnemonic
            # `xor ecx, ecx; mov cl, byte [eax + bytes]`: the index comes from a byte table.
            if byte_table is None and not seen_ja and op == "mov" and len(prior.operands) == 2 \
                    and prior.operands[0].type == cx.X86_OP_REG and prior.operands[1].type == cx.X86_OP_MEM \
                    and prior.operands[1].size == 1 and prior.reg_name(prior.operands[0].reg) in family \
                    and prior.operands[1].mem.index == 0 and prior.operands[1].mem.base != 0:
                byte_table = (prior.operands[1].mem.disp & 0xFFFFFFFF, prior.reg_name(prior.operands[1].mem.base))
                index = byte_table[1]
                family_cleared = False
                continue
            if byte_table is not None and not seen_ja and op == "xor" and len(prior.operands) == 2 \
                    and prior.operands[0].type == cx.X86_OP_REG and prior.operands[1].type == cx.X86_OP_REG \
                    and prior.operands[0].reg == prior.operands[1].reg and prior.reg_name(prior.operands[0].reg) \
                    == ins.reg_name(operand.mem.index):
                family_cleared = True
                family = self.REGISTER_FAMILY.get(index)
                if family is None:
                    return None
                continue
            if op == "ja":
                seen_ja = True
                continue
            bound = None
            if op == "cmp" and seen_ja and len(prior.operands) == 2 \
                    and prior.operands[0].type == cx.X86_OP_REG and prior.reg_name(prior.operands[0].reg) == index:
                if prior.operands[1].type == cx.X86_OP_IMM:
                    bound = prior.operands[1].imm
                elif prior.operands[1].type == cx.X86_OP_REG:
                    # 10.69: `mov ecx, 7 … cmp eax, ecx; ja` (swrRace_MainMenu, swrRace_GetDebugGameValueEntry): the bound is the
                    # immediate of the last write to that register in the same straight run.
                    bound_register = prior.reg_name(prior.operands[1].reg)
                    bound_family = self.REGISTER_FAMILY.get(bound_register)
                    if bound_family is None:
                        return None
                    for earlier in reversed(window[:position]):
                        source = self.decode(earlier)
                        source_op = source.mnemonic
                        if source_op.startswith("j") or source_op == "call":
                            return None
                        _, source_written = source.regs_access()
                        if not any(source.reg_name(r) in bound_family for r in source_written):
                            continue
                        if source_op == "mov" and len(source.operands) == 2 and source.operands[0].type == cx.X86_OP_REG \
                                and source.reg_name(source.operands[0].reg) == bound_register \
                                and source.operands[1].type == cx.X86_OP_IMM:
                            bound = source.operands[1].imm
                        break
                    if bound is None:
                        return None
            if bound is not None:
                count = bound + 1
                # 10.67: behind a byte table the bound only limits the byte index; the dword table has max(bytes) + 1 entries
                # (swrText_DrawString: 79 characters, 12 targets at 0x42e21e; swrObjElmo_F0). 10.69: direct tables up to 256
                # entries as well (swrObjElmo_SetAnimState: 67).
                if not 0 < count <= 256:
                    return None
                if byte_table is not None:
                    if not family_cleared:
                        return None
                    offset = byte_table[0] - self.low
                    if not 0 <= offset <= len(self.code) - count:
                        return None
                    count = max(self.code[offset:offset + count]) + 1
                table = operand.mem.disp & 0xFFFFFFFF
                targets = []
                for i in range(count):
                    offset = table + 4 * i - self.low
                    if not 0 <= offset <= len(self.code) - 4:
                        return None
                    target, = struct.unpack_from("<I", self.code, offset)
                    if not self.low <= target < self.high:
                        return None
                    targets.append(target)
                return targets
            _, written = prior.regs_access()
            if any(prior.reg_name(r) in family for r in written) or op.startswith("j") or op == "call":
                return None
        return None

    def discover(self, entry):
        cx = self.cx
        function = Function(entry)
        work = [entry]
        while work:
            address = work.pop()
            history = []
            while address not in function.insns:
                if address in WORKER_STOPS and address != entry:
                    function.stops.add(address)
                    work.extend(WORKER_STOPS[address])
                    break
                if not self.low <= address < self.high:
                    function.problems.append(f"leaves code at {address:08x}")
                    break
                ins = self.decode(address)
                if ins is None:
                    function.problems.append(f"undecodable at {address:08x}")
                    break
                function.insns[address] = ins
                history.append(address)
                op = ins.mnemonic.split()[-1]
                operand = ins.operands[0] if ins.operands else None
                following = address + ins.size
                if op == "call":
                    if operand is not None and operand.type == cx.X86_OP_IMM:
                        if operand.imm != following:
                            function.calls.add(operand.imm)
                    elif operand is not None and operand.type == cx.X86_OP_MEM and operand.mem.base == 0 \
                            and operand.mem.index == 0 and operand.mem.segment == 0 \
                            and (operand.mem.disp & 0xFFFFFFFF) in CALL_SLOTS:
                        slot = operand.mem.disp & 0xFFFFFFFF
                        function.slot_calls[address] = slot
                        function.calls.update(CALL_SLOTS[slot])
                    else:
                        function.indirect_calls.add(address)
                    address = following
                    continue
                if op == "jmp":
                    if operand is not None and operand.type == cx.X86_OP_IMM:
                        target = operand.imm
                        if target != entry and target in self.entries:
                            function.tails.add(target)
                        else:
                            work.append(target)
                    elif (targets := self.jump_table(history, ins)) is not None:
                        function.jumptables[address] = targets
                        work.extend(targets)
                    else:
                        function.indirect_jumps.add(address)
                    break
                if op.startswith("j") or op.startswith("loop"):
                    target = operand.imm
                    if target != entry and target in self.entries:
                        function.tails.add(target)
                    else:
                        work.append(target)
                    address = following
                    continue
                if op == "ret":
                    break
                if op in EXCLUDED_OPS:
                    function.problems.append(f"{op} at {address:08x}")
                    break
                address = following
        # The old path's main loop sees every call target and return address,
        # other addresses only where a lifted block starts.
        returns = {address + ins.size for address, ins in function.insns.items()
                   if ins.mnemonic.split()[-1] == "call"}
        for address in function.insns:
            if address in self.specials and address not in REVIEWED_SPECIAL:
                if address == entry:
                    function.entry_site = True
                elif address in returns or address in self.lifted:
                    function.sites.add(address)
            if tick.FACE_LIST_PACK <= address < tick.FACE_LIST_SUBMIT:
                function.problems.append(f"face list packer at {address:08x}")
        if entry in HAND_C:
            if [problem.split()[0] for problem in function.problems] != [HAND_C[entry][0]] or function.calls or function.tails or function.sites:
                raise ValueError(f"function written by hand {entry:08x} looks different: {function.problems}")
            function.problems.clear()
        return function

    def flag_effects(self, ins):
        cx = self.cx
        reads = writes = 0
        flags = ins.eflags
        for i, name in enumerate(FLAG_NAMES):
            if flags & getattr(cx, f"X86_EFLAGS_TEST_{name}"):
                reads |= 1 << i
            for kind in ("MODIFY", "RESET", "SET", "UNDEFINED"):
                constant = getattr(cx, f"X86_EFLAGS_{kind}_{name}", 0)
                if constant and flags & constant:
                    writes |= 1 << i
        if ins.mnemonic.split()[-1] in ("pushf", "pushfd"):
            reads = (1 << len(FLAG_NAMES)) - 1
        return reads, writes

    def successors(self, function, address):
        ins = function.insns[address]
        op = ins.mnemonic.split()[-1]
        operand = ins.operands[0] if ins.operands else None
        following = address + ins.size
        if op == "ret":
            return []
        if op == "jmp":
            if address in function.jumptables:
                return sorted(set(function.jumptables[address]))
            target = operand.imm
            return [target] if target in function.insns and target not in function.tails else []
        if op.startswith("j") or op.startswith("loop"):
            target = operand.imm
            return [following] + ([target] if target in function.insns and target not in function.tails else [])
        return [following] if following in function.insns else []

    def flag_liveness(self, function):
        """Backward liveness of the six arithmetic flags over the function's CFG."""
        live_in = {address: 0 for address in function.insns}
        changed = True
        while changed:
            changed = False
            for address in sorted(function.insns, reverse=True):
                ins = function.insns[address]
                op = ins.mnemonic.split()[-1]
                out = 0
                for successor in self.successors(function, address):
                    out |= live_in.get(successor, 0)
                if op == "call":
                    out = 0  # flags are dead across calls (checked separately at return sites)
                reads, writes = self.flag_effects(ins)
                value = reads | (out & ~writes)
                if value != live_in[address]:
                    live_in[address] = value
                    changed = True
        return live_in

    def return_site_live(self, site, limit=24):
        """Flags read after a call returns, before they are written (straight paths, bounded)."""
        ins = self.decode(site)
        pending = [(site + ins.size, 0, 0)]
        seen = set()
        while pending:
            address, written, steps = pending.pop()
            if (address, written) in seen or steps > limit or not self.low <= address < self.high:
                continue
            seen.add((address, written))
            ins = self.decode(address)
            if ins is None:
                return True
            op = ins.mnemonic.split()[-1]
            reads, writes = self.flag_effects(ins)
            if reads & ~written:
                return True
            written |= writes
            if written == (1 << len(FLAG_NAMES)) - 1 or op in ("ret", "call"):
                continue
            operand = ins.operands[0] if ins.operands else None
            following = address + ins.size
            if op == "jmp":
                if operand is None or operand.type != self.cx.X86_OP_IMM:
                    return True
                pending.append((operand.imm, written, steps + 1))
            elif op.startswith("j") or op.startswith("loop"):
                pending.append((operand.imm, written, steps + 1))
                pending.append((following, written, steps + 1))
            else:
                pending.append((following, written, steps + 1))
        return False


def closure(program, roots):
    functions = {}
    work = collections.deque(sorted(roots))
    while work:
        entry = work.popleft()
        if entry in functions:
            continue
        if entry in tick.FTOL:
            continue
        function = program.discover(entry)
        functions[entry] = function
        if entry in RARE:
            function.problems.append("rare: stays on the old path")
            continue
        # tick.BRIDGES (time, input bits, engine and music sounds) ran in the emulator until 09.83, at 0.2 ms and more for each
        # entry; the Win32 and sound calls inside them go to the host directly (gog_start.c direct_host_call, race_tick_draw).
        # 10.70: the race flow build lifts the face list (generate_race_tick.py --flow removes it from the bridges); its packer is a
        # WORKER_STOP, the rest translates.
        face_list = entry == tick.FACE_LIST and tick.FACE_LIST_PACK in WORKER_STOPS
        if (entry in tick.SCENE_BRIDGES and not face_list) or entry == tick.FLOAT_FORMAT:
            function.problems.append("host bridge or special runtime routine")
        for callee in function.calls | function.tails:
            if callee == tick.FTOL.start:
                continue
            work.append(callee)
    for function in functions.values():
        for callee in function.calls | function.tails:
            if callee in functions:
                functions[callee].callers.add(function.entry)
        live = program.flag_liveness(function)
        if live[function.entry]:
            names = [n for i, n in enumerate(FLAG_NAMES) if live[function.entry] >> i & 1]
            function.problems.append(f"flags live at entry: {'/'.join(names)}")
        for address, ins in function.insns.items():
            if ins.mnemonic.split()[-1] == "call":
                following = address + ins.size
                if following in live and live[following]:
                    function.problems.append(f"flags live after call at {address:08x}")
    # Every direct caller in the program must leave the flags dead after the return.
    for function in functions.values():
        for site in program.call_sites(function.entry):
            if program.return_site_live(site):
                function.problems.append(f"caller {site:08x} reads flags after return")
                break
    # Translation problems (unsupported instructions) count like the others.
    every = set(functions) | {tick.FTOL.start}
    for function in functions.values():
        if not function.problems:
            try:
                translate_function(program, function, every, functions)
            except ValueError as error:
                function.problems.append(f"translation: {error}")
    # Calls to rejected functions run on the old path (NX_OLD_CALL).
    rejected = {entry for entry, function in functions.items() if function.problems}
    return functions, rejected


def native_callee(target, accepted, functions):
    """A direct call runs natively only into an accepted function without a special entry."""
    return target in accepted and not functions[target].entry_site


def worker_call(target, accepted, functions):
    """How CPU2 may call this function directly: NX_CALL, NX_HOOK_CALL or None."""
    if target not in accepted or target not in functions:
        return None
    if not functions[target].entry_site or target in WORKER_PLAIN:
        return "NX_CALL"
    return "NX_HOOK_CALL" if target in WORKER_ENTRIES else None


def translate_function(program, function, accepted, functions):
    if function.entry in HAND_C:
        return "\n".join([f"/* {program.names.get(function.entry, '')} (written by hand) */", f"NX_FUNC({function.entry:08X})", "{",
                          "    NX_ENTER();", f"    NX_WHERE(0x{function.entry:08X}u);", HAND_C[function.entry][1], "nx_exit:",
                          "    NX_EXIT();", "}", ""])
    lifter = program.lifter
    lifter.jumptables = dict(function.jumptables)
    insns = function.insns
    order = sorted(insns)
    labels = set()
    loops = set()  # targets of backward jumps: the shadow run counts them
    for address in order:
        ins = insns[address]
        op = ins.mnemonic.split()[-1]
        operand = ins.operands[0] if ins.operands else None
        if (op.startswith("j") or op.startswith("loop")) and operand is not None \
                and operand.type == program.cx.X86_OP_IMM and operand.imm in insns \
                and operand.imm not in function.tails:
            labels.add(operand.imm)
            if operand.imm <= address:
                loops.add(operand.imm)
    for address, targets in function.jumptables.items():
        labels.update(targets)
        loops.update(t for t in targets if t <= address)
    falls = set()
    for i, address in enumerate(order):
        ins = insns[address]
        op = ins.mnemonic.split()[-1]
        following = address + ins.size
        ends = op in ("ret", "jmp")
        if not ends and (i + 1 == len(order) or order[i + 1] != following):
            if following not in insns and following not in function.stops:
                raise ValueError(f"fallthrough out of function at {address:08x}")
            falls.add(address)
            labels.add(following)
    if order[0] != function.entry:
        labels.add(function.entry)
    for address in function.sites & set(WORKER_SITES):
        missing = [t for t in WORKER_SITES[address] if t not in insns]
        if missing:
            raise ValueError(f"target of site {address:08x} outside the function: {missing}")
        labels.update(WORKER_SITES[address])
    for address in function.stops:
        missing = [t for t in WORKER_STOPS[address] if t not in insns]
        if missing:
            raise ValueError(f"target of stop {address:08x} outside the function: {missing}")
        labels.update(WORKER_STOPS[address])

    body = []
    for address in order:
        ins = insns[address]
        op = ins.mnemonic.split()[-1]
        if address in labels:
            body.append(f"L_{address:08X}: ;")
        if address in loops:
            body.append(f"    NX_LOOP(0x{address:08X}u);")
        if address in function.sites:
            # The dispatcher handles this address: it runs the rest of the function.
            if address in WORKER_PLAIN:
                body.append(f"    NX_SITE_PLAIN(0x{address:08X}u);")
            elif address in WORKER_SITES:
                go = " ".join(f"NX_GO({t:08X})" for t in WORKER_SITES[address])
                body.append(f"    NX_SITE_HOOK(0x{address:08X}u, {go});")
            else:
                body.append(f"    NX_LEAVE(0x{address:08X}u); /* special address */")
        following = address + ins.size
        if address in function.slot_calls:
            slot = function.slot_calls[address]
            choices = " else ".join(f"if (nx_t == 0x{t:08X}u) NX_CALL({t:08X});" for t in CALL_SLOTS[slot])
            source = (f"{{ const uint32_t nx_t = rd32(0x{slot:08X}u); push32(c, 0x{address + ins.size:08X}u); "
                      f"{choices} else race_native_fault(nx_t, 5); }}")
            if any(t not in accepted for t in CALL_SLOTS[slot]):
                raise ValueError(f"slot call to rejected function at {address:08x}")
        elif op in ("div", "idiv"):
            operand = ins.operands[0]
            divisor = lifter.src(ins, operand)
            signed = "true" if op == "idiv" else "false"
            source = f"NX_DIVIDE({divisor}, {operand.size * 8}, {signed}, 0x{address:08X}u);"
        else:
            lines = lifter.translate(ins, labels)
            source = " ".join(lines)
            if ins.mnemonic.startswith("rep") and op.startswith(("movs", "stos")):
                if source not in REP_TEXT:
                    raise ValueError(f"unexpected rep text at {address:08x}: {source}")
                source = REP_TEXT[source]
            if address in function.indirect_calls:
                source = source.replace("_ct", "nx_call")
                old = "dispatch(c, nx_call); }"
                if source.count(old) != 1:
                    raise ValueError(f"unexpected indirect call text at {address:08x}: {source}")
                # NX_ICALL runs a translated target directly (like NX_CALL),
                # any other target on the old path.
                if following in function.sites and following in WORKER_PLAIN:
                    call = f"NX_SITE_ICALL(nx_call, 0x{following:08X}u);"
                elif following in function.sites:
                    call = "NX_LEAVE(nx_call);"
                else:
                    call = f"NX_ICALL(nx_call, 0x{following:08X}u);"
                source = source.replace(old, call + " }")
            if address in function.indirect_jumps:
                match = re.fullmatch(r"/\* indirect jmp \*/ dispatch_jmp\(c, (.+)\); return;", source)
                if not match:
                    raise ValueError(f"unexpected indirect jmp text at {address:08x}: {source}")
                source = f"NX_LEAVE({match[1]});"
            if address in function.jumptables:
                # The cmp/ja bound keeps the index inside the table.
                source = source.replace("dispatch_jmp(c, _jt); return; }", "race_native_fault(_jt, 3); }")
            if address in tick.VIEW_PRIVATE_OPERANDS:
                operand = tick.VIEW_PRIVATE_OPERANDS[address] + "("
                if source.count(operand) != 1:
                    raise ValueError(f"unexpected private view operand at {address:08x}")
                source = source.replace(operand, "nx_view_" + operand, 1)
            if not lines or lifter.is_sse(ins) or any(mark in source for mark in REJECT_MARKS):
                raise ValueError(f"untranslatable {ins.mnemonic} {ins.op_str} at {address:08x}: {source}")
            if op in ("fnstsw", "fstsw"):
                source = source.replace("(uint16_t)c->fpu_sw", "nx_status(c)").replace("c->fpu_sw & 0xFFFFu", "nx_status(c)")
            if match := CALL_TEXT.fullmatch(source):
                target = int(match[2], 16)
                direct = worker_call(target, accepted, functions)
                if following in function.sites and direct and (following in WORKER_PLAIN or following in WORKER_SITES):
                    source = f"push32(c, 0x{match[1]}u); NX_SITE_CALL({direct}, {target:08X});"
                elif following in function.sites:
                    # Calls and returns at special addresses stay together on the old path.
                    source = f"push32(c, 0x{match[1]}u); NX_LEAVE(0x{target:08X}u);"
                elif target == tick.FTOL.start:
                    source = f"push32(c, 0x{match[1]}u); NX_FTOL();"
                elif native_callee(target, accepted, functions):
                    call = "NX_BRIDGE_CALL" if target in BRIDGED else "NX_CALL"
                    source = f"push32(c, 0x{match[1]}u); {call}({target:08X});"
                elif direct:
                    source = f"push32(c, 0x{match[1]}u); NX_DIRECT_CALL({direct}, {target:08X}, 0x{match[1]}u);"
                else:
                    source = f"push32(c, 0x{match[1]}u); NX_OLD_CALL(0x{target:08X}u, 0x{match[1]}u);"
            elif op == "ret":
                match = RET_TEXT.fullmatch(source)
                if not match:
                    raise ValueError(f"unexpected ret text {source}")
                source = f"c->esp += {match[1]}; goto nx_exit;"
            else:
                def tail(match):
                    target = int(match[1], 16)
                    if target == tick.FTOL.start:
                        return "NX_FTOL(); goto nx_exit;"
                    if not native_callee(target, accepted, functions):
                        return f"NX_LEAVE(0x{target:08X}u);"
                    call = "NX_BRIDGE_CALL" if target in BRIDGED else "NX_CALL"
                    return f"{call}({target:08X}); goto nx_exit;"
                source = TAIL_TEXT.sub(tail, source)
            if "dispatch" in source or re.search(r"\breturn\b", source):
                raise ValueError(f"unresolved control flow at {address:08x}: {source}")
            source = tick.defer_parity_reads(source)
        body.append("    " + source + f" /* {address:08x} {ins.mnemonic} {ins.op_str} */")
        if address in falls:
            body.append(f"    goto L_{address + ins.size:08X};")
    for address in sorted(function.stops):
        go = " ".join(f"NX_GO({t:08X})" for t in WORKER_STOPS[address])
        body.append(f"L_{address:08X}: ;")
        body.append(f"    NX_SITE_HOOK(0x{address:08X}u, {go});")
        body.append(f"    NX_LEAVE(0x{address:08X}u); /* not translated (WORKER_STOPS) */")
    name = program.names.get(function.entry, "")
    lines = [f"/* {name} */" if name else "", f"NX_FUNC({function.entry:08X})", "{", "    NX_ENTER();", f"    NX_WHERE(0x{function.entry:08X}u);"]
    if any(mark in line for line in body for mark in YIELDING if mark != "NX_OLD_CALL(" and mark != "NX_ICALL("):
        lines.append("    NX_LEAVE_SETUP();")
    if order[0] != function.entry:
        lines.append(f"    goto L_{function.entry:08X};")
    lines.extend(body)
    lines.extend(["nx_exit:", "    NX_EXIT();", "}", ""])
    return "\n".join(line for line in lines if line != "")


def native_cpu_header(checkout):
    """The CPU model of the race tick, with memory and the x87 stack replaced."""
    cpu = x87_helpers.correct((checkout / "runtime/recomp32_cpu/cpu.h").read_text())
    # 11.40: sar on 8 and 16 bits with a count above the width fills with the sign; `m << (sz * 8 - cnt)` shifted by a negative number
    # and gave 0 on ARM (difftest, 0x436196). The block translation keeps the old helper: its recorded branch profile depends on it.
    old = "uint32_t ext = (v & s) ? (m << (sz * 8 - cnt)) & m : 0;"
    if cpu.count(old) != 1:
        raise ValueError("Unexpected pcrecomp CPU header: op_sar")
    cpu = cpu.replace(old, "uint32_t ext = !(v & s) ? 0 : cnt >= (uint32_t)(sz * 8) ? m : (m << (sz * 8 - cnt)) & m;")
    old = "c->cf = (v >> (cnt - 1)) & 1; uint32_t r = ((v >> cnt) | ext) & m;"
    if cpu.count(old) != 1:
        raise ValueError("Unexpected pcrecomp CPU header: op_sar")
    cpu = cpu.replace(old, "c->cf = cnt > (uint32_t)(sz * 8) ? ext & 1 : (v >> (cnt - 1)) & 1; uint32_t r = ((v >> cnt) | ext) & m;")
    # Same struct and parity storage as race_tick_cpu_inherited.h in --flow mode.
    cpu = cpu.replace("    int      fpu_top;", "    int      fpu_top;\n    uint8_t fpu_valid;")
    cpu = tick.defer_parity_storage(cpu)
    if cpu.count("extern uint32_t g_image_delta;") != 1:
        raise ValueError("Unexpected pcrecomp CPU header")
    cpu = cpu.replace("extern uint32_t g_image_delta;", "/* g_image_delta: 0, see native_runtime.h */")
    cpu = re.sub(r"return \*\(uint(8|16|32)_t\s*\*\)\(uintptr_t\)a;",
                 r"uint\1_t v; nx_read(a, &v, sizeof(v)); return v;", cpu)
    cpu = re.sub(r"\*\(uint(8|16|32)_t\s*\*\)\(uintptr_t\)a = v;", r"nx_write(a, &v, sizeof(v));", cpu)
    cpu = re.sub(r"memcpy\(([^,]+), \(void \*\)\(uintptr_t\)(a|addr), ([^)]+)\);", r"nx_read(\2, \1, \3);", cpu)
    cpu = re.sub(r"memcpy\(\(void \*\)\(uintptr_t\)(a|addr), ([^,]+), ([^)]+)\);", r"nx_write(\1, \2, \3);", cpu)
    replaced = 0
    for name in ("fpush", "fpop", "fst"):
        pattern = re.compile(rf"^static inline [^\n]*\b{name}\(CPU \*c[^\n]*\n", re.MULTILINE)
        cpu, count = pattern.subn("", cpu)
        replaced += count
    if replaced != 3 or "c->st[" in cpu or "race_tick_" in cpu:
        raise ValueError("Unexpected pcrecomp CPU header")
    # 11.35 (main list step 4): GCC kept 57-61 % of the weighted guest accesses in native_functions.c as calls to an out-of-line
    # rd32/wr32/rdf32 (flacher-speicher-schaetzung.md). NX_HELPER_INLINE (native_runtime.h) forces them inline;
    # NATIVE_HELPERS_ALWAYS_INLINE=0 builds the old code.
    # 11.51: the flags of add, sub and the like as well. In 23 long functions GCC called them (332 places), and with a pointer to c in
    # its hands it kept the registers in memory around each call; inline, most of the flags are never computed.
    helpers = ("rd8", "rd16", "rd32", "wr8", "wr16", "wr32", "rd64", "wr64", "push32", "pop32",
               "flags_add", "flags_sub", "flags_logicz", "flags_incs", "flags_decs",
               "rdf32", "rdf64", "rdi16", "rdi32", "rdi64", "wrf32", "wrf64", "wri16", "wri32", "wri64")
    forced = 0
    for name in helpers:
        pattern = re.compile(rf"^static inline ([^\n(]*?\b{name}\s*\()", re.MULTILINE)
        cpu, count = pattern.subn(r"static inline NX_HELPER_INLINE \1", cpu)
        forced += count
    if forced != len(helpers):
        raise ValueError(f"Unexpected pcrecomp CPU header: {forced} of {len(helpers)} access helpers")
    return cpu


def write_parts(out, variant, entries, count, texts, functions, table):
    """The translations of one variant in `count` files and its table in one more.

    11.42: one file of 160,000 instructions kept one core of the build busy for 20 minutes and took 3.4 GiB. Each part holds the
    functions of an address range, and its own copy of the very short functions it calls: only those did GCC inline in the single file.
    11.51: on CPU2 the smallest ones (WORKER_INLINE_INSTRUCTIONS) and WORKER_INLINE are always inline, also in the part that holds them.
    """
    def inlined(target):
        function = functions[target]
        return variant and (target in WORKER_INLINE or len(function.insns) <= WORKER_INLINE_INSTRUCTIONS
                            and not function.calls and not function.tails and not any(mark in texts[target] for mark in YIELDING))

    def called(entry):
        return {target for target in functions[entry].calls | functions[entry].tails
                if target in texts and re.search(rf"(?<!\w){target:08X}[,)]", texts[entry])}

    head = ["#define RACE_NATIVE_WORKER 1"] if variant else []
    head.append('#include "native_runtime.h"')
    total, before, parts = sum(len(functions[entry].insns) for entry in entries), 0, [[] for _ in range(count)]
    for entry in entries:
        parts[min(before * count // total, count - 1)].append(entry)
        before += len(functions[entry].insns)
    for number, own in enumerate(parts):
        copies, seen, work = set(), {entry for entry in own if not inlined(entry)}, [target for entry in own for target in called(entry)]
        while work:
            target = work.pop()
            if target not in seen:
                seen.add(target)
                if inlined(target) or len(functions[target].insns) <= COPY_INSTRUCTIONS:
                    copies.add(target)
                    work.extend(called(target))
        lines = head + [f"#define race_native_{variant}{entry:08X} race_native_{variant}copy_{entry:08X}" for entry in sorted(copies)]
        lines += [f"NX_FUNC({entry:08X});" for entry in sorted(seen - copies)]
        kind = {entry: "static inline __attribute__((always_inline)) " if inlined(entry) else "static " for entry in copies}
        lines += [f"{kind[entry]}NX_FUNC({entry:08X});" for entry in sorted(copies)]
        lines += [texts[entry].replace("NX_FUNC(", kind[entry] + "NX_FUNC(", 1) for entry in sorted(copies)]
        lines += [texts[entry] for entry in own if entry not in copies]
        # The function itself, for the table and the other part, under its own name after everything that uses the copy.
        for entry in own:
            if entry in copies:
                lines += [f"#undef race_native_{variant}{entry:08X}", texts[entry]]
        tick.update(out / f"native_functions_{variant}{number}.c", "\n".join(lines) + "\n")
    tick.update(out / f"native_functions_{variant}table.c",
                "\n".join(head + [f"NX_FUNC({entry:08X});" for entry in entries] + table) + "\n")


def main():
    if len(sys.argv) < 6:
        raise SystemExit("usage: generate_native_functions.py GAME.EXE SW_RACER_RE/src PCRECOMP OUT DISPATCHER_SOURCES...")
    exe = Path(sys.argv[1]).read_bytes()
    symbols, checkout, out = map(Path, sys.argv[2:5])
    sources = [Path(path) for path in sys.argv[5:]]
    names = symbol_names(symbols)
    # Block starts of the old path's lifted pages (built from the same template).
    pages = Path(os.environ.get("NATIVE_LIFTED_PAGES", out.parent / "race-flow-recomp"))
    lifted = {int(a, 16) for page in sorted(pages.glob("page_*.c"))
              for a in re.findall(r"case 0x([0-9a-fA-F]{8})u:", page.read_text(errors="replace"))}
    if not lifted:
        raise SystemExit(f"no lifted pages in {pages}")
    program = Program(exe, checkout, names, special_addresses(sources), lifted)
    handlers = event_handlers(program.sections)
    roots = set(TICK_ROOTS) | set(EXPLORE_ROOTS) | set(handlers)
    functions, rejected = closure(program, roots)
    # 11.40: the call targets come from a search for E8 bytes, which also finds them inside other instructions: `mov [ebp - 0x18], 2`
    # made the branch 0x48c9ad of stdMath_SinCosFast a function of its own, and its hand-over waited for a return address that is none.
    inside = {address + i for function in functions.values() for address, ins in function.insns.items() for i in range(1, ins.size)}
    called = {target for function in functions.values() for target in function.calls}
    false_entries = {entry for entry in functions if entry not in names and entry not in roots and entry not in called
                     and program.call_sites(entry) and all(site in inside for site in program.call_sites(entry))}
    if false_entries:
        print("Not functions (E8 inside an instruction): " + ", ".join(f"{entry:08x}" for entry in sorted(false_entries)))
        program.entries -= false_entries
        functions, rejected = closure(program, roots)
    accepted = sorted(set(functions) - rejected)

    out.mkdir(parents=True, exist_ok=True)
    # 11.40: CPU2 draws; its variant holds the call trees of the scene, the HUD and the face lists only (a fifth of the code).
    worker = set()
    work = [entry for entry in WORKER_ROOTS | WORKER_ENTRIES if entry in functions]
    while work:
        entry = work.pop()
        if entry not in worker:
            worker.add(entry)
            function = functions[entry]
            work.extend(target for target in function.calls | function.tails if target in functions)
    code = ['#include "native_runtime.h"', ""]
    code.extend(f"NX_FUNC({entry:08X});" for entry in accepted)
    code.append("")
    instructions = 0
    texts = {}
    for entry in accepted:
        texts[entry] = translate_function(program, functions[entry], set(accepted), functions)
        # Changes to the game wished by the user, at one instruction each: (function, line, new line).
        for changed_entry, line, changed in GAME_CHANGES:
            if changed_entry == entry:
                if texts[entry].count(line) != 1:
                    raise SystemExit(f"game change: {texts[entry].count(line)} places for {line}")
                texts[entry] = texts[entry].replace(line, changed)
                functions[entry].calls |= {int(target, 16) for target in re.findall(r"NX_CALL\((\w+)\)", changed)}
        code.append(texts[entry] if entry in worker else "#if !RACE_NATIVE_WORKER\n" + texts[entry] + "\n#endif")
        instructions += len(functions[entry].insns)
    # A function may hand over to the old path if it does so itself or calls one that may.
    # NX_ICALL may hand over or run a callee that does.
    may_yield = {entry for entry, text in texts.items()
                 if any(mark in text for mark in YIELDING)}
    changed = True
    while changed:
        changed = False
        for entry in accepted:
            if entry in may_yield:
                continue
            function = functions[entry]
            if any(native_callee(t, set(accepted), functions) and t in may_yield
                   for t in function.calls | function.tails):
                may_yield.add(entry)
                changed = True
    table = ["#if !RACE_NATIVE_SHADOW && !RACE_NATIVE_WORKER",
                 "const uint32_t race_native_layout[] = {sizeof(CPU), offsetof(CPU, eax), offsetof(CPU, edi),",
                 "    offsetof(CPU, cf), offsetof(CPU, st), offsetof(CPU, fpu_top), offsetof(CPU, fpu_valid),",
                 "    offsetof(CPU, fpu_sw), offsetof(CPU, fs_base)};",
                 "const uint32_t race_native_bridged[] = {"
                 + ", ".join(f"0x{a:08X}u" for a in sorted(BRIDGED)) + "};",
                 f"const unsigned race_native_bridged_count = {len(BRIDGED)};", "#endif"]
    table.append("const RaceNativeEntry NX_TABLE[] = {")
    table.extend(("" if entry in worker else "#if !RACE_NATIVE_WORKER\n")
                + f"    {{0x{entry:08X}u, NX_NAME({entry:08X}), "
                f"{(NX_ENTRY_SITE if functions[entry].entry_site else 0) | (NX_MAY_YIELD if entry in may_yield else 0)}u}},"
                + ("" if entry in worker else "\n#endif") for entry in accepted)
    table.append("};")
    table.append("const unsigned NX_TABLE_COUNT = sizeof(NX_TABLE) / sizeof(*NX_TABLE);")
    # Everything in one file: for the shadow variant and the tools. The game is compiled from the parts below.
    tick.update(out / "native_functions.c", "\n".join(code + table) + "\n")
    tick.update(out / "native_functions_shadow.c",
                '#define RACE_NATIVE_SHADOW 1\n#if VITA_GOG_NATIVE_SHADOW\n#include "native_functions.c"\n#else\n'
                '/* CMake option VITA_GOG_NATIVE_SHADOW: only for the marker native-shadow (11.40). */\n'
                '#include "native_runtime.h"\nconst RaceNativeEntry NX_TABLE[1] = {{0}};\nconst unsigned NX_TABLE_COUNT = 0;\n#endif\n')
    write_parts(out, "", accepted, PARTS, texts, functions, table)
    write_parts(out, "worker_", [entry for entry in accepted if entry in worker], WORKER_PARTS, texts, functions, table)
    tick.update(out / "native_cpu.h", native_cpu_header(checkout))

    report = []
    for entry in sorted(functions):
        function = functions[entry]
        state = "native" if entry not in rejected else "rejected"
        name = names.get(entry, "?")
        notes = []
        if entry not in rejected:
            if function.entry_site:
                notes.append("special entry")
            if function.sites:
                notes.append(f"{len(function.sites)} special addresses")
            if entry in may_yield:
                notes.append("hands over")
        report.append(f"{state:8s} {entry:08x} {len(function.insns):5d} {name}"
                      + (f"  [{', '.join(notes)}]" if notes else ""))
        for problem in function.problems:
            report.append(f"         - {problem}")
    tick.update(out / "native_report.txt", "\n".join(report) + "\n")
    roots_ok = sorted(root for root in TICK_ROOTS if root in accepted)
    # Native entries the dispatcher can reach: since the old path runs parts of
    # translated functions, every accepted function can be called from it.
    entries = accepted
    lines = [f"{entry:08x} {len(functions[entry].insns)} {names.get(entry, '?')}" for entry in entries]
    tick.update(out / "native_entries.txt", "\n".join(lines) + "\n")
    print(f"CPU2: {len(worker & set(accepted))} functions, {sum(len(functions[e].insns) for e in worker & set(accepted))} x86 instructions")
    print(f"Native functions: {len(accepted)} of {len(functions)} in the closure, {instructions} x86 instructions")
    print(f"Hand over to the old path: {len(may_yield)}, special entry: "
          f"{sum(functions[e].entry_site for e in accepted)}")
    print(f"Accepted tick roots: {len(roots_ok)} of {len(TICK_ROOTS)}")
    print(f"Event handlers: {sum(h in accepted for h in handlers)} of {len(handlers)} accepted")
    for handler, slot in sorted(handlers.items()):
        if handler not in accepted:
            print(f"  rejected event handler {handler:08x} {slot}: {functions[handler].problems[0]}")
    for root in TICK_ROOTS:
        if root not in accepted:
            print(f"  rejected root {root:08x} {TICK_ROOTS[root]}: {functions[root].problems[0]}")


if __name__ == "__main__":
    main()
