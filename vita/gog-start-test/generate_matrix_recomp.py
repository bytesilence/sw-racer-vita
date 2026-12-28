"""Lift verified GOG geometry routines into the local diagnostic build."""

import re
import shutil
import struct
import sys
import zlib
from pathlib import Path

import x87_helpers


ROUTINES = {
    "matrix": (0x00493270, 0x0049330F),
    "clip": (0x0049C9F0, 0x0049CD35),
}


def read_code(exe, entry, end_address):
    if len(exe) != 872448 or zlib.crc32(exe) != 0xF7EB1244:
        raise ValueError("Expected the supported English GOG executable")
    pe, = struct.unpack_from("<I", exe, 0x3C)
    section_count, = struct.unpack_from("<H", exe, pe + 6)
    optional_size, = struct.unpack_from("<H", exe, pe + 20)
    image_base, = struct.unpack_from("<I", exe, pe + 24 + 28)
    section_table = pe + 24 + optional_size
    for i in range(section_count):
        _, address, size, raw = struct.unpack_from("<4I", exe, section_table + 40 * i + 8)
        start = entry - image_base - address
        end = end_address - image_base - address
        if 0 <= start < end <= size:
            return exe[raw + start:raw + end]
    raise ValueError("Geometry function is outside the executable sections")


def lift_function(exe, lifter_class, entry, end_address, fallthrough=False):
    code = read_code(exe, entry, end_address)
    if fallthrough:
        code += b"\xc3"
    lifter = lifter_class(None, len(code))
    instructions = list(lifter.md.disasm(code, entry))
    if sum(i.size for i in instructions) != len(code) or instructions[-1].mnemonic != "ret":
        raise ValueError("The geometry function must decode completely and end in ret")
    return lifter.lift_function(code, entry)


def lift_lighting(exe, lifter_class):
    normalize = lift_function(exe, lifter_class, 0x00492440, 0x004924A4)
    lighting = lift_function(exe, lifter_class, 0x00490550, 0x0049074E)
    if lighting.count("dispatch(c, 0x00492440u);") != 1 or lighting.count("rd32((0x00DF7F2Cu))") != 1:
        raise ValueError("Unexpected lighting helper or camera pointer")
    lighting = lighting.replace("(CPU *c)", "(CPU *c, const void *camera)", 1)
    lighting = lighting.replace("dispatch(c, 0x00492440u);", "L_00492440(c);")
    lighting = lighting.replace("rd32((0x00DF7F2Cu))", "(uintptr_t)camera")
    lifted = normalize + "\n\n" + lighting
    constants = (0x004AF7D0, 0x004AF92C, 0x004AF938)
    values = []
    for i, address in enumerate(constants):
        value, = struct.unpack("<I", read_code(exe, address, address + 4))
        values.append(f"0x{value:08X}u")
        lifted = lifted.replace(f"(0x{address:08X}u)", f"((uintptr_t)&constants[{i}])")
    return "static const uint32_t constants[] = {" + ", ".join(values) + "};\n\n" + lifted


def lift_collision(exe, lifter_class):
    routines = (
        (0x00480670, 0x00480683), (0x0042F8C0, 0x0042F901), (0x0042F9B0, 0x0042F9E3),
        (0x0042F9F0, 0x0042FA47), (0x004314F0, 0x00431594), (0x00441040, 0x00441385),
        (0x00442470, 0x00442550), (0x00442550, 0x00442714), (0x00442720, 0x00442C2D),
        (0x00442C30, 0x00443105),
    )
    addresses = {entry for entry, _ in routines}
    fields = {
        0x004C1774: "accept_front", 0x0050C5CC: "accept_back", 0x00E98284: "mesh",
        0x00E98250: "hit.found", 0x00E98254: "hit.node", 0x00E98258: "hit.distance",
        0x00E98E40: "ray[0]",
    }
    for i in range(3):
        fields[0x00E98260 + i * 4] = f"maximum[{i}]"
        fields[0x00E98270 + i * 4] = f"minimum[{i}]"
        fields[0x00E98290 + i * 4] = f"hit.normal[{i}]"
        fields[0x00E98E60 + i * 4] = f"hit.point[{i}]"
    constants = ((0x004AC6A8, 4), (0x004ACA50, 4), (0x004ACA54, 4), (0x004ACA58, 8),
                 (0x004ACA60, 4), (0x004ACA68, 8), (0x004ACA70, 8), (0x004ACA78, 4))
    replacements = {address: f"((uintptr_t)&state->{field})" for address, field in fields.items()}
    definitions = ['#include "collision_geometry.h"']
    for address, size in constants:
        raw = read_code(exe, address, address + size)
        words = ", ".join(f"0x{int.from_bytes(raw[i:i + 4], 'little'):08X}u" for i in range(0, size, 4))
        name = f"constant_{address:08X}"
        definitions.append(f"_Alignas(8) static const uint32_t {name}[] = {{{words}}};")
        replacements[address] = f"((uintptr_t){name})"

    def link_call(match):
        target = int(match[1], 16)
        if target not in addresses:
            raise ValueError(f"Unexpected collision helper at {target:#010x}")
        return f"L_{target:08X}(c, state);"

    used = set()

    def rebase_address(match):
        address = int(match[1], 16)
        if address in replacements:
            used.add(address)
            return replacements[address]
        if 0x004A0000 <= address < 0x01000000:
            raise ValueError(f"Unexpected collision data reference at {address:#010x}")
        return match[0]

    bodies = []
    for entry, end in routines:
        lifted = lift_function(exe, lifter_class, entry, end)
        name = f"L_{entry:08X}"
        linkage = "" if entry in (0x00442720, 0x00442C30) else "static "
        lifted = lifted.replace(f"void {name}(CPU *c)\n{{",
                                f"{linkage}void {name}(CPU *c, CollisionState *state)\n{{\n    (void)state;", 1)
        lines = []
        for line in lifted.splitlines():
            source, marker, comment = line.partition("/*")
            source = re.sub(r"dispatch\(c, (0x[0-9A-F]+)u\);", link_call, source)
            source = re.sub(r"\b(0x[0-9A-F]+)u\b", rebase_address, source)
            lines.append(source + marker + comment)
        bodies.append("\n".join(lines))
    if used != set(replacements):
        raise ValueError("Collision globals or constants changed")
    return "\n".join(definitions) + "\n\n" + "\n\n".join(bodies)


def lift_pod_contact(exe, lifter_class):
    routines = (
        (0x00480670, 0x00480683), (0x00480650, 0x00480669), (0x0042F3E0, 0x0042F53E),
        (0x0042F7B0, 0x0042F7C9), (0x0042F7D0, 0x0042F7E9), (0x0042F8C0, 0x0042F901),
        (0x0042F9B0, 0x0042F9E3), (0x0042F9F0, 0x0042FA47), (0x0042FA50, 0x0042FA75),
        (0x0042FA80, 0x0042FAB1), (0x004774F0, 0x00477844), (0x004791D0, 0x00479547),
        (0x00479550, 0x0047991B), (0x00479F78, 0x0047A053),
    )
    completed = set()
    used_globals = set()
    globals_by_address = {0x00E22A40: "delta", 0x00E2712C: "slope_angle"}
    region = routines[-1][0]

    def link_call(match):
        target = int(match[1], 16)
        if target == 0x00450C00:
            return "state->has_event = true; return;"
        if target not in completed:
            raise ValueError(f"Unexpected pod-contact helper at {target:#010x}")
        return f"L_{target:08X}(c, state); if (state->has_event) return;"

    def rebase_address(match):
        address = int(match[1], 16)
        if 0x004AC000 <= address < 0x004AE000:
            return f"((uintptr_t)(state->constants + 0x{address - 0x004AC000:04X}u))"
        if address in globals_by_address:
            used_globals.add(address)
            return f"((uintptr_t)&state->{globals_by_address[address]})"
        if 0x004A0000 <= address < 0x01000000:
            raise ValueError(f"Unexpected pod-contact data reference at {address:#010x}")
        return match[0]

    bodies = ['#include "pod_contact_state.h"']
    for entry, end in routines:
        lifted = lift_function(exe, lifter_class, entry, end, fallthrough=entry == region)
        name = f"L_{entry:08X}"
        signature = f"void {name}(CPU *c, PodContactState *state)"
        if entry != region:
            signature = "static " + signature
        lines = [signature, "{", "    (void)state;"]
        for line in lifted.splitlines()[2:]:
            source, marker, comment = line.partition("/*")
            source = re.sub(r"dispatch\(c, (0x[0-9A-F]+)u\);", link_call, source)
            source = re.sub(r"\b(0x[0-9A-F]+)u\b", rebase_address, source)
            lines.append(source + marker + comment)
        bodies.append("\n".join(lines))
        completed.add(entry)
    if used_globals != set(globals_by_address):
        raise ValueError("Pod-contact globals changed")
    return "\n\n".join(bodies)


def lift_spline_matrix(exe, lifter_class):
    routines = (
        (0x00480670, 0x00480683), (0x0042F8C0, 0x0042F901), (0x0042F9B0, 0x0042F9E3),
        (0x0042F9F0, 0x0042FA47), (0x0042FB10, 0x0042FB32), (0x0042FB40, 0x0042FB62),
        (0x00430AB0, 0x00430B73), (0x0044E660, 0x0044EA9A), (0x0044EAA0, 0x0044EC35), (0x0044EC40, 0x0044ED7B),
        (0x0044ED80, 0x0044EEA7),
    )
    step_entry = 0x0044EAA0
    point_words = {0x0044EAE7: 2, 0x0044EB1C: 0, 0x0044EB9C: 4, 0x0044EBBF: 0, 0x0044EBC9: 0, 0x0044EBF6: 0}
    bodies = ['#include "spline_curve.h"']
    completed = set()

    def link_call(match):
        target = int(match[1], 16)
        if target == step_entry:
            return "step_segment(c, state); if (state->rejected) return;"
        if target not in completed:
            raise ValueError(f"Unexpected spline helper at {target:#010x}")
        suffix = " if (state->rejected) return;" if target == 0x0044EC40 else ""
        return f"L_{target:08X}(c, state);{suffix}"

    def rebase_address(match):
        address = int(match[1], 16)
        if address == 0x00E22A40:
            return "((uintptr_t)&state->delta)"
        if 0x004AC000 <= address < 0x004AD000:
            return f"((uintptr_t)(state->constants + 0x{address - 0x004AC000:03X}u))"
        if 0x004C3C38 <= address <= 0x004C3D78 and (address - 0x004C3C38) % 64 == 0:
            return f"((uintptr_t)(state->basis + 0x{address - 0x004C3C38:03X}u))"
        if 0x004A0000 <= address < 0x01000000:
            raise ValueError(f"Unexpected spline data reference at {address:#010x}")
        return match[0]

    for entry, end in routines:
        lifted = lift_function(exe, lifter_class, entry, end)
        linkage = "" if entry == routines[-1][0] else "static "
        lines = [f"{linkage}void L_{entry:08X}(CPU *c, SplineMatrixState *state)", "{", "    (void)state;"]
        if entry == 0x0044E660:
            lines.extend("""
    if (state->curve_math) {
        const uint32_t *spline = (const uint32_t *)(uintptr_t)rd32(c->esp + 4);
        const uint32_t *nodes = (const uint32_t *)(uintptr_t)rd32(c->esp + 16);
        float *out = (float *)(uintptr_t)rd32(c->esp + 20);
        spline_curve_sample(state->basis, (const void *)(uintptr_t)spline[3], nodes,
            spline[0] & 0xffff, rd8(c->esp + 8), rdf32(c->esp + 12), out);
        c->esp += 4;
        return;
    }
""".strip("\n").splitlines())
        for line in lifted.splitlines()[2:]:
            source, marker, comment = line.partition("/*")
            source = re.sub(r"dispatch\(c, (0x[0-9A-F]+)u\);", link_call, source)
            source = re.sub(r"\b(0x[0-9A-F]+)u\b", rebase_address, source)
            if entry == step_entry and marker:
                instruction = int(comment.split(":", 1)[0], 16)
                if instruction in point_words:
                    source, count = re.subn(r"rd16\((\([^()]+\))\)",
                        rf"spline_matrix_point_word(state, \1, {point_words[instruction]})", source)
                    if count != 1:
                        raise ValueError("Expected one segment link read")
                    source = source.rstrip() + " if (state->rejected) return; "
            if entry == 0x0044ED80 and marker and comment.startswith(" 0044EDE2:"):
                lines.extend("""
    if (state->direct_orientation) {
        float *sample = (float *)(uintptr_t)(c->esp + 0x28);
        c->eax = rd32(c->esp + 0x60);
        float *matrix = (float *)(uintptr_t)c->eax;
        const float threshold = rdf32((uintptr_t)(state->constants + 0x6a8));
        spline_curve_matrix(sample, threshold, matrix, c);
        c->edx = rd32(c->eax + 52);
        c->ecx = rd32(c->eax + 56);
        c->eax += 48;
        c->esi = pop32(c);
        c->esp = flags_add(c, c->esp, 0x54, 4);
        c->esp += 4;
        return;
    }
""".strip("\n").splitlines())
            lines.append(source + marker + comment)
        bodies.append("\n".join(lines))
        if entry == step_entry:
            bodies.append("""
static void step_segment(CPU *c, SplineMatrixState *state)
{
    if (++state->transitions > 8 || !state->allow_transitions) {
        state->rejected = true;
        return;
    }
    uint32_t *spline = (uint32_t *)(uintptr_t)rd32(c->esp + 4);
    uint32_t *cursor = (uint32_t *)(uintptr_t)rd32(c->esp + 12);
    memcpy(cursor + 4, state->point_ids, sizeof(state->point_ids));
    spline[3] = state->points;
    L_0044EAA0(c, state);
    spline[3] = (uintptr_t)(state->mapped_points ? state->mapped_points : state->nodes);
    if (!state->rejected && !spline_matrix_points(state, cursor)) {
        state->rejected = true;
    }
}
""".strip())
        completed.add(entry)
    return "\n\n".join(bodies)


def lift_race_rotation(exe, lifter_class):
    routines = (
        (0x00480670, 0x00480683), (0x0042F8C0, 0x0042F901), (0x0042F9B0, 0x0042F9E3),
        (0x0042F380, 0x0042F3AB), (0x0042F3E0, 0x0042F53E), (0x0042F540, 0x0042F554),
        (0x00425980, 0x004259A4), (0x004813A0, 0x0048151D), (0x00481520, 0x00481612),
        (0x00481620, 0x004816A6), (0x00425BA0, 0x00425D09), (0x00431150, 0x0043138C),
    )
    bodies = []
    linked = set()

    def link_call(match):
        target = int(match[1], 16)
        if target not in linked:
            raise ValueError(f"Unexpected rotation helper at {target:#010x}")
        return f"L_{target:08X}(c, constants);"

    def rebase(match):
        address = int(match[1], 16)
        if 0x004AC000 <= address < 0x004AE008:
            return f"((uintptr_t)(constants + 0x{address - 0x004AC000:04X}u))"
        if 0x004A0000 <= address < 0x01000000:
            raise ValueError(f"Unexpected rotation data at {address:#010x}")
        return match[0]

    for entry, end in routines:
        linked.add(entry)
        code = lift_function(exe, lifter_class, entry, end)
        storage = "" if entry in (0x00425BA0, 0x00431150) else "static "
        lines = [f"{storage}void L_{entry:08X}(CPU *c, const uint8_t *constants)", "{", "    (void)constants;"]
        for line in code.splitlines()[2:]:
            statement, marker, comment = line.partition("/*")
            statement = re.sub(r"dispatch\(c, (0x[0-9A-F]+)u\);", link_call, statement)
            statement = re.sub(r"\b(0x[0-9A-F]+)u\b", rebase, statement)
            if comment.startswith(" 00481603:"):
                statement = statement.rstrip() + " c->eip = 0x00481608u; "
            lines.append(statement + marker + comment)
        bodies.append("\n".join(lines))
    return "\n\n".join(bodies)


def main():
    exe, checkout, out = map(Path, sys.argv[1:4])
    routine = sys.argv[4]
    sys.path.insert(0, str(checkout / "tools/lift"))
    from lift32_cpu import Lifter

    binary = exe.read_bytes()
    if routine == "light":
        lifted = lift_lighting(binary, Lifter)
    elif routine == "mesh_matrix":
        lifted = lift_function(binary, Lifter, 0x00492B70, 0x00492D46) + "\n\n"
        lifted += lift_function(binary, Lifter, *ROUTINES["matrix"])
    elif routine == "collision":
        lifted = lift_collision(binary, Lifter)
    elif routine == "pod_contact":
        lifted = lift_pod_contact(binary, Lifter)
    elif routine == "spline_matrix":
        lifted = lift_spline_matrix(binary, Lifter)
    elif routine == "race_rotation":
        lifted = lift_race_rotation(binary, Lifter)
    else:
        lifted = lift_function(binary, Lifter, *ROUTINES[routine])
    if any(marker in lifted for marker in ("TODO", "dispatch(", "abort(")):
        raise ValueError("The geometry function needs an unsupported lift operation")
    if routine == "clip":
        # Replace this routine's nine writable scratch globals with per-call storage.
        slots = {0x00DFAA04 + 4 * i: i for i in range(9)}
        used = set()

        def replace_global(match):
            address = int(match[1], 16)
            used.add(address)
            return f"((uintptr_t)&scratch[{slots[address]}])"

        lifted = lifted.replace("(CPU *c)", "(CPU *c, uint32_t scratch[9])", 1)
        lines = []
        for line in lifted.splitlines():
            statement, marker, comment = line.partition("/*")
            statement = re.sub(r"\b(0x00DFAA[0-9A-F]{2})u\b", replace_global, statement)
            lines.append(statement + marker + comment)
        if used != set(slots):
            raise ValueError("Unexpected clipping scratch addresses")
        lifted = "\n".join(lines)
    out.mkdir(parents=True, exist_ok=True)
    (out / f"{routine}_lifted.c").write_text('#include "cpu.h"\n\n' + lifted + '\n')
    (out / "cpu.h").write_text(x87_helpers.correct((checkout / "runtime/recomp32_cpu/cpu.h").read_text()))
    shutil.copyfile(checkout / "LICENSE", out / "LICENSE")


if __name__ == "__main__":
    main()
