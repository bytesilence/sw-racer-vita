"""Compile the GOG race tick and the functions reached from its call graph."""

import collections
import re
import struct
import sys
from tempfile import TemporaryDirectory
import zlib
from pathlib import Path

import x87_helpers


START = 0x445991
END = 0x445A05
ROOTS = {START}
# Keep the host-facing timer and input paths on their existing adapters.
BRIDGES = {0x426920, 0x440DF0, 0x480540, 0x4276C0, 0x427880}
SCENE = 0x44DB70
HUD = 0x483CB0
HUD_OCCLUSION = 0x42BE60
FACE_LIST = 0x48DF30
FACE_LIST_PACK = 0x48E027
FACE_LIST_SUBMIT = 0x48E461
MESH_FACE_LOOP = 0x48F5F1
TRACK_RECORD_CONSUMER = 0x48F180
MESH_GROUP_START = 0x44CA00
BOUNDED_GROUP = 0x44CA6D
BOUNDED_MESH = 0x44CC23
MESH_GROUP_RECORDS = 0x44CAF7
MESH_GROUP_RECORDS_END = 0x44CBD4
POD_LOD_COMPARE = 0x4707F4
COLLISION_CHILD_BOUNDARIES = {0x444C9D, 0x444CD4, 0x444CEC}
COLLISION_BOX_BOUNDARIES = {0x44495A, 0x444AB3, 0x444BDA}
POD_CONNECTION_BOUNDARIES = {0x481DC0, 0x481E42, 0x481F3C, 0x481FEB, 0x48EB60, 0x481C17}
PLAYER_CONTROL = 0x46BEC0
SPLINE_MATRIX = 0x44ED80
PERSPECTIVE_PROJECT_SQUARE_LIST = 0x490310
# Keep committed raster lists on the existing ordered submission path.
SCENE_BRIDGES = {FACE_LIST, 0x48F5F1}
MESH_PROFILE_BOUNDARIES = {0x44CDC1, 0x44D7C0, 0x44DAD4, 0x48F210, 0x48F27A, 0x48DCE0, 0x48DD80}
SCENE_KERNEL_BOUNDARIES = {0x48F2A4, 0x48F2BC, 0x48F2D8, 0x48F2F0, 0x48F5F1, 0x48F6D8}
# The runtime handles this CRT routine as a single x87 conversion.
FTOL = range(0x49ED20, 0x49ED47)
FLOAT_FORMAT = 0x4A2900
MENU_PRELUDE, MENU_PRELUDE_END, MENU_TREE = 0x423592, 0x4235A6, 0x415020
MENU_DEFAULT_CALLBACK = 0x415850
MENU_WIDGET_ROOTS = {0x415B80, 0x415CA0, 0x415ED0, 0x416130, 0x416370, 0x416690,
                     0x416820, 0x417940, 0x417BE0, 0x41AC00}
PREVIEW_ALLOC = 0x48D7E0
# The original slow paths allocate a fresh arena or use the C heap.
PREVIEW_ALLOC_SLOW = {0x48D7EF, 0x48D833}
CHUNK = 0x1000
# Only these operands belong to the view's two private data areas. The
# identical RNG routine uses the live seed when the simulation dispatches it.
VIEW_PRIVATE_OPERANDS = {
    0x4816B0: "rd8", 0x4816BE: "wr8", 0x4816C7: "rd32", 0x4816DC: "wr32",
    0x44FF97: "rd32", 0x44FFE1: "rd32", 0x44FFFA: "rd8",
    0x4500BE: "rd16", 0x4500C2: "rd16", 0x4500CE: "rd32", 0x4500E7: "wr32",
    0x450280: "rd32",
}
# The lifter emits uppercase hex digits for taken branches and lowercase for fallthroughs.
DIRECT_JUMP = re.compile(r"race_tick_jump\(c, (0x[0-9a-fA-F]+)u\); return;")
# Keep the frequently called vehicle math and motion code together. Calls to
# host adapters and less common functions return to the normal dispatcher.
VEHICLE_UPDATES = (0x47AB40, 0x47B520)
VEHICLE_RANGES = (
    (0x42F300, 0x431800),  # trigonometry, vectors, and matrices
    (0x445640, 0x445680),  # collision matrix flags
    (0x44AE40, 0x44B050),  # steering integrator
    (0x450E70, 0x451050),  # candidate search
    (0x4744B0, 0x474D80),  # spline cursor and orientation
    (0x476390, 0x47B9E0),  # vehicle motion, contact, and response
    (0x480650, 0x480680),  # damping and square root
)
DIRECT_CALL = re.compile(r"race_tick_call\(c, (0x[0-9a-fA-F]+)u\); return;")
VEHICLE_INLINE_LEAVES = {0x42F6E0, 0x42F700, 0x42F720, 0x42FA50, 0x42FA80}
LEAF_X87_PUSH = re.compile(r"fpush\(c, (.+)\);")
LEAF_X87_STORE = re.compile(r"(wrf32\(.+, )\*fst\(c, 0\)(\);) fpop\(c\);")


def inline_vehicle_leaf(blocks, target, following):
    body = blocks[target][:-1]
    if (target not in VEHICLE_INLINE_LEAVES or not body or body[-1] != 'race_tick_ret(c, 0); return;'
            or any('return;' in line for line in body[:-1])):
        return None
    lines = ['{']
    value_open = False
    for line in body[:-1]:
        if match := LEAF_X87_PUSH.fullmatch(line):
            if value_open:
                return None
            lines.append(f'{{ double value = {match[1]};')
            value_open = True
        elif value_open and (match := LEAF_X87_STORE.fullmatch(line)):
            lines.append(f'{match[1]}value{match[2]}')
            lines.append('const unsigned top = (c->fpu_top + 7) & 7;')
            lines.append('c->st[top] = value; c->fpu_valid &= ~(1u << top); }')
            value_open = False
        elif value_open:
            if not line.startswith('*fst(c, 0) = '):
                return None
            lines.append(line.replace('*fst(c, 0)', 'value'))
        else:
            lines.append(line)
    if value_open:
        return None
    lines.append(f'race_tick_ret(c, 0); if (c->eip == 0x{following:08x}u) goto vehicle_{following:08x}; return; }}')
    return ' '.join(lines)


def vehicle_update_code(blocks, exits):
    cluster = {}
    pending = collections.deque(VEHICLE_UPDATES)
    host_exits = exits - set(VEHICLE_UPDATES)
    while pending:
        address = pending.popleft()
        if (address in cluster or address not in blocks or address in host_exits
                or not any(start <= address < end for start, end in VEHICLE_RANGES)):
            continue
        body = blocks[address]
        cluster[address] = body
        for line in body:
            for branch in (DIRECT_JUMP, DIRECT_CALL):
                if match := branch.search(line):
                    pending.append(int(match[1], 16))

    lines = ['#define RACE_TICK_VEHICLE_CODE 1', '#include "race_tick_cpu.h"',
             'unsigned race_tick_vehicle_step(CPU *c, unsigned limit, unsigned entry_depth)',
             '{', '    unsigned blocks = 0;', 'dispatch:', '    switch (c->eip) {']
    lines.extend(f'    case 0x{pc:08x}u: goto vehicle_{pc:08x};' for pc in sorted(cluster))
    lines.extend(['    default: return blocks;', '    }'])
    for pc, body in sorted(cluster.items()):
        lines.extend([f'vehicle_{pc:08x}:',
                      f'    if (blocks == limit) {{ c->eip = 0x{pc:08x}u; return blocks; }}',
                      '    ++blocks;'])
        following = DIRECT_JUMP.fullmatch(body[-1])
        following = int(following[1], 16) if following else None
        for line in body:
            if match := DIRECT_JUMP.search(line):
                target = int(match[1], 16)
                if target in cluster:
                    line = line[:match.start()] + f'goto vehicle_{target:08x};' + line[match.end():]
            elif match := DIRECT_CALL.search(line):
                target = int(match[1], 16)
                if target in cluster:
                    leaf = inline_vehicle_leaf(cluster, target, following) if following in cluster else None
                    call = leaf or f'race_tick_call(c, {match[1]}u); goto vehicle_{target:08x};'
                    line = line[:match.start()] + call + line[match.end():]
            elif line.startswith('race_tick_ret(c,'):
                line = line.replace('return;', 'if (race_tick_vehicle_return(c, entry_depth)) goto dispatch; return;')
            lines.append('    ' + re.sub(r"\breturn;", "return blocks;", line))
    lines.append('}')
    return "\n".join(lines) + "\n", len(cluster)


INT_OP = {"add": "+", "sub": "-", "and": "&", "or": "|", "xor": "^",
          "cmp": "-", "test": "&", "inc": "+", "dec": "-", "neg": "-"}
ARITHMETIC_FLAGS = frozenset(("cf", "pf", "af", "zf", "sf", "of"))
LOGICAL_FLAGS = ARITHMETIC_FLAGS - {"af"}
INC_DEC_FLAGS = ARITHMETIC_FLAGS - {"cf"}
FLAG_NEUTRAL = frozenset(("mov", "movsx", "movzx", "lea", "push", "pop", "nop", "not", "xchg",
                          "fld", "fst", "fstp", "fxch", "fild", "fist", "fistp",
                          "fadd", "faddp", "fsub", "fsubp", "fsubr", "fsubrp",
                          "fmul", "fmulp", "fdiv", "fdivp", "fdivr", "fdivrp", "fabs", "fchs"))


def discard_overwritten_flags(lifter, block, body):
    """Carry no assumptions across a block, call, or unclassified instruction."""
    overwritten = set()
    removed = 0
    for i in range(len(block) - 1, -1, -1):
        ins = block[i]
        op = ins.mnemonic
        if op in FLAG_NEUTRAL:
            continue
        if op in ("adc", "sbb"):
            overwritten = set(ARITHMETIC_FLAGS - {"cf"})
            continue
        if op not in INT_OP:
            overwritten.clear()
            continue
        written = (LOGICAL_FLAGS if op in ("and", "or", "xor", "test") else
                   INC_DEC_FLAGS if op in ("inc", "dec") else ARITHMETIC_FLAGS)
        if written <= overwritten:
            dst = ins.operands[0]
            left = lifter.src(ins, dst)
            right = lifter.src(ins, ins.operands[1]) if len(ins.operands) > 1 else "1u"
            if op == "neg":
                left, right = "0u", left
            value = f"((uint32_t)({left}) {INT_OP[op]} (uint32_t)({right}))"
            # Keep memory reads even when the comparison result is unused.
            body[i] = f"(void){value};" if op in ("cmp", "test") else lifter.dst_write(ins, dst, value)
            removed += 1
        overwritten.update(written)
    return removed


def defer_parity_reads(source):
    return re.sub(r"\bc->pf\b", "race_x86_parity(c)", source)


def defer_parity_storage(source):
    # Store the low result byte. For an explicit flag write, 0 has even
    # parity and 1 has odd parity, so those two bytes encode both values.
    source = source.replace("/* flags as discrete bits (0/1) */", "/* flags as bits, with parity retained as a result byte */")
    source = source.replace("uint32_t cf, zf, sf, of, pf, af;", "uint32_t cf, zf, sf, of, pf_operand, af;")
    source = re.sub(r"\bc->pf = parity8\(([^;]+)\);", r"c->pf_operand = (uint8_t)(\1);", source)
    source = re.sub(r"\bc->pf = ([^;]+);", r"c->pf_operand = (\1) ^ 1u;", source)
    source = defer_parity_reads(source)
    decl = "static inline uint32_t race_x86_parity(const CPU *c)"
    source = source.replace("static inline uint32_t eflags_pack(", decl + ";\n\nstatic inline uint32_t eflags_pack(")
    return source.replace("/* logical ops (AND/OR/XOR/TEST):", decl +
                          "\n{\n    return parity8((uint8_t)c->pf_operand);\n}\n\n/* logical ops (AND/OR/XOR/TEST):")


def update(path, content):
    if not path.is_file() or path.read_text() != content:
        path.write_text(content)


def pe_sections(data):
    if len(data) != 872448 or zlib.crc32(data) != 0xF7EB1244:
        raise ValueError("Expected the supported English GOG executable")
    pe, = struct.unpack_from("<I", data, 0x3C)
    count, = struct.unpack_from("<H", data, pe + 6)
    size, = struct.unpack_from("<H", data, pe + 20)
    base, = struct.unpack_from("<I", data, pe + 24 + 28)
    first = pe + 24 + size
    sections = []
    for i in range(count):
        section = first + i * 40
        _, address, length, offset = struct.unpack_from("<4I", data, section + 8)
        flags, = struct.unpack_from("<I", data, section + 36)
        sections.append((base + address, data[offset:offset + length], flags))
    return sections


def compile_tick(exe, symbols, profile, checkout, out, mode, extra_roots=frozenset(), view_private=True):
    sys.path.insert(0, str(checkout / "tools/lift"))
    from capstone.x86 import X86_OP_IMM, X86_OP_MEM
    from lift32_cpu import Lifter

    sections = pe_sections(exe)
    low, code, _ = next(s for s in sections if s[2] & 0x20000000)
    high = low + len(code)
    lifter = Lifter(None, high)
    lifter.func_start, lifter.func_end = low, high
    lifter.jumptables = {}

    def read(address, length):
        for base, payload, _ in sections:
            if base <= address < base + len(payload):
                return payload[address - base:address - base + length]
        return b""

    roots = ROOTS | extra_roots
    bridges = BRIDGES | SCENE_BRIDGES if mode else BRIDGES
    if mode:
        roots.add(SCENE)
        roots.update(SCENE_KERNEL_BOUNDARIES)
    if mode in ("--hud", "--list", "--flow"):
        roots.add(HUD)
    if mode in ("--list", "--flow"):
        roots.update((FACE_LIST, FACE_LIST_PACK, FACE_LIST_SUBMIT))
        bridges.remove(FACE_LIST)
        bridges.add(FACE_LIST_PACK)
    if mode == "--flow":
        roots.update(MESH_PROFILE_BOUNDARIES)
        roots.add(HUD_OCCLUSION)
        bridges.remove(MESH_FACE_LOOP)
        bridges.remove(FACE_LIST_PACK)
        roots.update(POD_CONNECTION_BOUNDARIES | COLLISION_CHILD_BOUNDARIES | COLLISION_BOX_BOUNDARIES)
        roots.update((POD_LOD_COMPARE, PLAYER_CONTROL, PERSPECTIVE_PROJECT_SQUARE_LIST, MESH_GROUP_RECORDS, MESH_GROUP_RECORDS_END,
                      FLOAT_FORMAT, PREVIEW_ALLOC, MENU_PRELUDE, MENU_TREE, MENU_DEFAULT_CALLBACK))
        bridges.update(PREVIEW_ALLOC_SLOW | {MENU_PRELUDE_END})
    for file in symbols.rglob("*.h"):
        source = file.read_bytes()
        for name, address in re.findall(rb"#define\s+(\w+)_ADDR\s*\(?\s*(0x[0-9a-fA-F]+)", source):
            if name.startswith((b"swrObj", b"swrEvent", b"swrRace", b"swrViewport", b"swrModel", b"rdMath")):
                roots.add(int(address, 16))
    frames = {}
    durations = {}
    samples = []
    for line in (profile.read_text() if profile.is_file() else "").splitlines():
        if match := re.match(r"drive_frame=(\d+) at_us=(\d+)", line):
            frames[int(match[1])] = int(match[2])
        elif match := re.match(r"frame_phases=(\d+) sim_us=(\d+)", line):
            durations[int(match[1])] = int(match[2])
        elif match := re.match(r"guest_pc_sample_us=(\d+) address=(0x[0-9a-f]+)", line):
            samples.append((int(match[1]), int(match[2], 16)))
    windows = [(start, start + durations[i + 1]) for i, start in frames.items() if i + 1 in durations]
    roots.update(address for ts, address in samples if any(start <= ts <= end for start, end in windows))

    todo = collections.deque(sorted(roots))
    instructions = {}
    decoded = {}
    edges = {}
    entries = set()
    while todo:
        address = todo.popleft()
        entries.add(address)
        while (low <= address < high and address not in instructions and address not in bridges
               and address not in FTOL and address != END):
            ins = next(lifter.md.disasm(code[address - low:address - low + 15], address, count=1), None)
            if ins is None:
                break
            nxt = address + ins.size
            op = ins.mnemonic.split()[-1]
            operand = ins.operands[0] if ins.operands else None
            imm = operand.imm if operand is not None and operand.type == X86_OP_IMM else None
            instructions[address] = ins
            if op == "call":
                edges[address] = "call"
                if imm is not None:
                    todo.append(imm)
                todo.append(nxt)
                break
            if op.startswith("j") or op.startswith("loop"):
                edges[address] = "jump"
                if imm is not None:
                    todo.append(imm)
                elif op == "jmp" and operand is not None and operand.type == X86_OP_MEM and operand.mem.scale == 4:
                    table = read(operand.mem.disp & 0xffffffff, 32 * 4)
                    for index in range(0, len(table) - 3, 4):
                        target, = struct.unpack_from("<I", table, index)
                        if not low <= target < high or abs(target - address) > 0x2000:
                            break
                        todo.append(target)
                if op != "jmp":
                    todo.append(nxt)
                break
            if op.startswith("ret") or op in ("int", "int3", "iret", "ud2", "hlt"):
                edges[address] = "return"
                break
            address = nxt

    # Treat unsupported instructions as an exit to Unicorn at the original PC.
    # Their architectural effects must never be approximated by the lifter.
    delegated = collections.Counter()
    excluded = {"int3", "int", "hlt", "ud2", "std", "fldcw", "fnclex", "fclex", "finit", "fninit",
                "fxsave", "fxrstor", "fnsave", "frstor", "cpuid", "rdtsc", "iret", "iretd", "retf"}
    for address, ins in instructions.items():
        op = ins.mnemonic.split()[-1]
        try:
            if op in ("div", "idiv"):
                operand = ins.operands[0]
                divisor = lifter.src(ins, operand)
                signed = "true" if op == "idiv" else "false"
                lines = [f"if (!race_tick_divide(c, {divisor}, {operand.size * 8}, {signed})) {{ "
                         f"race_tick_jump(c, 0x{address:08x}u); return false; }}"]
            else:
                lines = lifter.translate(ins, set())
        except (KeyError, NotImplementedError, ValueError, IndexError):
            lines = []
        source = " ".join(lines)
        if (not lines or op in excluded or lifter.is_sse(ins)
                or any(mark in source for mark in ("TODO", "abort(", "atomic_", "(uintptr_t)", " ignored",
                                                   "unimplemented", "unsupported", "int64_t _n="))):
            delegated[op] += 1
            decoded[address] = None
            continue
        if op == "ret":
            words = ins.operands[0].imm if ins.operands else 0
            source = f"race_tick_ret(c, {words}); return;"
        elif op == "call" and "dispatch(c," in source:
            source = re.sub(r"dispatch\(c,", "race_tick_call(c,", source) + " return;"
        else:
            source = source.replace("dispatch(c,", "race_tick_jump(c,").replace("dispatch_jmp(c,", "race_tick_jump(c,")
        if op == "fnstsw" or op == "fstsw":
            source = source.replace("(uint16_t)c->fpu_sw", "race_tick_status(c)").replace("c->fpu_sw & 0xFFFFu", "race_tick_status(c)")
        if mode == "--flow" and FACE_LIST_PACK <= address < FACE_LIST_SUBMIT and op == "fistp":
            target = lifter.addr_expr(ins, ins.operands[0])
            source = ("{ const double rounded = nearbyint(*fst(c, 0)); "
                      "const int32_t value = rounded >= INT32_MIN && rounded <= INT32_MAX ? (int32_t)rounded : INT32_MIN; "
                      f"wr32({target}, (uint32_t)value); fpop(c); }}")
        decoded[address] = defer_parity_reads(source) if mode == "--flow" else source

    blocks = {}
    flag_writes_removed = 0
    covered = set()
    pending = collections.deque(sorted(entries))
    while pending:
        start = pending.popleft()
        if start in blocks or decoded.get(start) is None:
            continue
        addr, block, body = start, [], []
        while addr in instructions:
            if decoded[addr] is None:
                break
            ins = instructions[addr]
            block.append(ins)
            emitted = decoded[addr]
            if mode == "--flow" and view_private and addr in VIEW_PRIVATE_OPERANDS:
                operand = VIEW_PRIVATE_OPERANDS[addr] + "("
                if emitted.count(operand) != 1:
                    raise ValueError(f"Unexpected private view operand at 0x{addr:08x}")
                emitted = emitted.replace(operand, "view_" + operand, 1)
            body.append(emitted)
            covered.add(addr)
            after = addr + ins.size
            addr = after
            if ins.address in edges or after in entries:
                break
            if len(body) == 48:
                entries.add(after)
                pending.append(after)
                break
        if mode == "--flow":
            flag_writes_removed += discard_overwritten_flags(lifter, block, body)
        body.append(f"race_tick_jump(c, 0x{addr:08x}u); return;")
        blocks[start] = body

    chunks = collections.defaultdict(list)
    for address, body in sorted(blocks.items()):
        chunks[address // CHUNK].append((address, body))
    # These PCs need dispatcher actions even when reached by a direct branch.
    exits = {START, END, SCENE, 0x483B92, HUD, 0x445A1F, FACE_LIST, FACE_LIST_PACK,
             FACE_LIST_SUBMIT, POD_LOD_COMPARE, PLAYER_CONTROL, SPLINE_MATRIX, 0x48DD2D, 0x48DDBE, 0x44C510} | SCENE_KERNEL_BOUNDARIES | bridges
    exits.update(POD_CONNECTION_BOUNDARIES | COLLISION_CHILD_BOUNDARIES | COLLISION_BOX_BOUNDARIES)
    exits.update({BOUNDED_GROUP, BOUNDED_MESH, MESH_GROUP_START, MESH_GROUP_RECORDS, MESH_GROUP_RECORDS_END, FLOAT_FORMAT, PREVIEW_ALLOC, 0x48E4BB})
    out.mkdir(parents=True, exist_ok=True)
    if mode == "--flow":
        exits.update(MESH_PROFILE_BOUNDARIES)
        vehicle_code, vehicle_blocks = vehicle_update_code(blocks, exits)
        update(out / "vehicle_update.c", vehicle_code)
        print(f"Vehicle update: {vehicle_blocks} linked blocks")
        exits.update(VEHICLE_UPDATES)
    exits.update(address + instructions[address].size for address, edge in edges.items() if edge == "call")
    link_count = 0
    for page, contents in chunks.items():
        local_entries = {address for address, _ in contents} - exits
        targets = {int(match[1], 16) for _, body in contents for line in body
                   for edge in (DIRECT_JUMP, DIRECT_CALL) for match in edge.finditer(line)
                   if int(match[1], 16) in local_entries} if mode == "--flow" else set()
        lines = ['#include "race_tick_cpu.h"']
        if TRACK_RECORD_CONSUMER in targets:
            lines.append("extern bool race_tick_track_record_dispatch;")
        lines.extend([f"bool race_tick_page_{page:x}(CPU *c)", "{"])
        if targets:
            lines.append("    unsigned links = race_tick_flow_fast ? (race_tick_chain_calls ? 31 : 7) : 0;")
        lines.append("switch (c->eip) {")
        for address, body in contents:
            lines.append(f"case 0x{address:08x}u:")
            if address in targets:
                lines.append(f"link_{address:08x}: ;")
            for line in body:
                match = DIRECT_JUMP.search(line) if targets else None
                if match and (target := int(match[1], 16)) in targets:
                    line = line[:match.start()] + (
                        f"race_tick_jump(c, {match[1]}u); if (links) {{ --links; goto link_{target:08x}; }} return;"
                    ) + line[match.end():]
                    link_count += 1
                elif targets and (match := DIRECT_CALL.search(line)) and (target := int(match[1], 16)) in targets:
                    guard = " && !race_tick_track_record_dispatch" if target == TRACK_RECORD_CONSUMER else ""
                    line = line[:match.start()] + (
                        f"race_tick_call(c, {match[1]}u); if (race_tick_chain_calls && links{guard}) "
                        f"{{ --links; goto link_{target:08x}; }} return;"
                    ) + line[match.end():]
                lines.append("    " + re.sub(r"\breturn;", "return true;", line))
        lines.extend(["default: return false;", "}", "}"])
        update(out / f"page_{page:x}.c", "\n".join(lines) + "\n")
    start, end = min(chunks), max(chunks)
    table = ['#include "race_tick_cpu.h"']
    table.extend(f"bool race_tick_page_{page:x}(CPU *c);" for page in chunks)
    table.append("static bool (*const tick_pages[])(CPU *) = {")
    table.extend(f"    [{page - start}] = race_tick_page_{page:x}," for page in chunks)
    table.extend(["};", "bool race_tick_step(CPU *c)", "{", "    const unsigned page = c->eip >> 12;",
                  f"    return page >= 0x{start:x} && page <= 0x{end:x} && tick_pages[page-0x{start:x}]",
                  f"        && tick_pages[page-0x{start:x}](c);", "}"])
    update(out / "table.c", "\n".join(table) + "\n")
    cpu = x87_helpers.correct((checkout / "runtime/recomp32_cpu/cpu.h").read_text())
    cpu = re.sub(r"return \*\(uint(8|16|32)_t\s*\*\)\(uintptr_t\)a;",
                 r"uint\1_t v; race_tick_read_operand(a, &v, sizeof(v)); return v;", cpu)
    cpu = re.sub(r"\*\(uint(8|16|32)_t\s*\*\)\(uintptr_t\)a = v;",
                 r"race_tick_write_operand(a, &v, sizeof(v));", cpu)
    cpu = re.sub(r"memcpy\(([^,]+), \(void \*\)\(uintptr_t\)(a|addr), ([^)]+)\);",
                 r"race_tick_read_operand(\2, \1, \3);", cpu)
    cpu = re.sub(r"memcpy\(\(void \*\)\(uintptr_t\)(a|addr), ([^,]+), ([^)]+)\);",
                 r"race_tick_write_operand(\1, \2, \3);", cpu)
    cpu = cpu.replace("    int      fpu_top;", "    int      fpu_top;\n    uint8_t fpu_valid;")
    cpu = cpu.replace("c->st[c->fpu_top] = v;", "c->st[c->fpu_top] = v; c->fpu_valid |= 1u << c->fpu_top;")
    cpu = cpu.replace("double v = c->st[c->fpu_top];", "double v = c->st[c->fpu_top]; c->fpu_valid &= ~(1u << c->fpu_top);")
    if mode == "--flow":
        cpu = defer_parity_storage(cpu)
    update(out / "race_tick_cpu_inherited.h", cpu)
    print(f"Race tick: {len(blocks)} blocks, {len(covered)} instructions, {len(chunks)} code pages")
    if mode == "--flow":
        print(f"Race flow: {link_count} same-page edges, {flag_writes_removed} overwritten flag writes removed")
    print("Delegated:", ", ".join(f"{name}={count}" for name, count in delegated.most_common(14)))


def compile_menu_widgets(exe, symbols, profile, checkout, out):
    destination = out / "menu-widgets"
    destination.mkdir(exist_ok=True)
    pages = {}
    with TemporaryDirectory(prefix="racer-widget-lift-") as trial:
        extra = Path(trial)
        # The widget pages keep the plain accesses they were generated and tested with (26 November, build-0815 template):
        # the private view operands belong to the race view only (23 December 2026, reproducible release build).
        compile_tick(exe, symbols, profile, checkout, extra, "--flow", MENU_WIDGET_ROOTS, view_private=False)
        for path in sorted(extra.glob("page_*.c")):
            extended = path.read_text()
            baseline = out / path.name
            original = baseline.read_text() if baseline.exists() else ""
            entries = re.compile(r"^case (0x[0-9A-Fa-f]+)u:", re.MULTILINE)
            existing = {int(pc, 16) for pc in entries.findall(original)}
            added = sorted({int(pc, 16) for pc in entries.findall(extended)} - existing)
            if not added:
                continue
            page = path.stem.removeprefix("page_")
            name = f"race_tick_widget_page_{page}"
            pages[page] = (name, added)
            update(destination / f"widget_page_{page}.c", extended.replace(f"race_tick_page_{page}(", f"{name}("))
    for stale in destination.glob("widget_page_*.c"):
        if stale.stem.removeprefix("widget_page_") not in pages:
            stale.unlink()
    table = ['#include "race_tick_cpu.h"']
    table.extend(f"bool {name}(CPU *c);" for name, _ in pages.values())
    table.extend(["bool race_tick_widget_step(CPU *c)", "{", "    switch (c->eip) {"])
    for name, added in pages.values():
        table.extend(f"        case 0x{pc:08x}u:" for pc in added)
        table.append(f"            return {name}(c);")
    table.extend(["        default: return false;", "    }", "}"])
    update(destination / "widget_table.c", "\n".join(table) + "\n")
    print(f"Menu widget extension: {len(pages)} additional code pages")


if __name__ == "__main__":
    game, symbols, profile, checkout, out = map(Path, sys.argv[1:6])
    mode = sys.argv[6:]
    if mode == ["--menu-widgets"]:
        if not (out / "table.c").is_file():
            raise SystemExit("Generate --flow into the target directory first")
        compile_menu_widgets(game.read_bytes(), symbols, profile, checkout, out)
    elif mode in ([], ["--scene"], ["--hud"], ["--list"], ["--flow"]):
        compile_tick(game.read_bytes(), symbols, profile, checkout, out, mode[0] if mode else None)
    else:
        raise SystemExit("Expected the optional --scene, --hud, --list, --flow, or --menu-widgets argument")
