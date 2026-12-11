#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""
patch_365.py - Binary patcher and boot bundle builder for 3.65-CEX (0x03650011).

Patches extracted 3.65-CEX binaries from FW_DIR after verifying original bytes
and checking PT_SCE_RELA relocations for overlap, repacks modified ELFs via
MKFSELF, and outputs:
  - build/patched/nsbl.bin                (24 MiB KD partition + hooks at 0x51200000)
  - build/patched/nsbl_net.bin            (26 MiB KD partition + hooks at 0x51200000)
  - build/patched/boot_bundle*.bin        (4 GameOS profile boot bundles)
  - build/patched/appmgr.skprx            (non-PFS, Title ID, FIOS2, debugger fixes)
  - build/patched/kd/*.skprx              (23 stock drivers + patched av_config, power,
                                           net_ps, sysmodule_net)
  - build/patched/us/libnetctl.suprx      (offline-safe SceLibNetCtl for Networking profiles)
"""

import os
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FW_DIR = os.environ.get("FW_DIR", "")
MKFSELF = os.environ.get("MKFSELF", "")
VITASDK = os.environ.get("VITASDK", "")
VITASDK_BIN = os.path.join(VITASDK, "bin") if VITASDK else ""


def _find_tool(name):
    if VITASDK_BIN:
        cand = os.path.join(VITASDK_BIN, name)
        if os.path.exists(cand):
            return cand
    found = shutil.which(name)
    if found:
        return found
    sys.exit(f"Missing required toolchain binary '{name}' (set VITASDK or add it to PATH)")


GCC = _find_tool("arm-vita-eabi-gcc")
AS = _find_tool("arm-vita-eabi-as")
LD = _find_tool("arm-vita-eabi-ld")
OBJCOPY = _find_tool("arm-vita-eabi-objcopy")
OBJDUMP = _find_tool("arm-vita-eabi-objdump")

OUT_DIR = os.path.join(ROOT, "build", "patched")
CAVES_DIR = os.path.join(ROOT, "tools", "caves")
NSBL_HOOKS_BIN = os.path.join(ROOT, "build", "nsbl_hooks.bin")

GAMEOS_OVERLAY_MAGIC = 0x534F4D47
GAMEOS_OVERLAY_MAX_FILES = 12
GAMEOS_MAX_NSBL_SIZE = 0x00030000
GAMEOS_MAX_BUNDLE_SIZE = 0x000C0000
HOOKS_PAD_SIZE = 0x4000


def align_up(val, alignment):
    return (val + alignment - 1) & ~(alignment - 1)


def _link_section(o_path, sec_name, entry_sym, base_va, defsyms, td):
    ld_script = os.path.join(td, "link.ld")
    e_path = os.path.join(td, "out.elf")
    b_path = os.path.join(td, "out.bin")
    objs = [o_path]
    if defsyms:
        sym_s = os.path.join(td, "syms.S")
        sym_o = os.path.join(td, "syms.o")
        lines = [".syntax unified\n"]
        for k, v in defsyms.items():
            # v | 1 => Thumb function, v even => ARM function
            lines.append(f".global {k}\n.type {k}, %function\n.set {k}, 0x{v:x}\n")
        open(sym_s, "w").writelines(lines)
        subprocess.run([AS, "-mcpu=cortex-a9", "-mthumb", sym_s, "-o", sym_o], check=True)
        objs.append(sym_o)
    with open(ld_script, "w") as f:
        f.write(
            f"ENTRY({entry_sym})\n"
            f"SECTIONS {{\n"
            f"    . = 0x{base_va:x};\n"
            f"    {sec_name} : {{ *({sec_name}) }}\n"
            f"    /DISCARD/ : {{ *(.ARM.*) *(.comment) *(.note*) }}\n"
            f"}}\n"
        )
    ld_cmd = [LD, "-nostdlib", "-T", ld_script] + objs + ["-o", e_path]
    subprocess.run(ld_cmd, check=True)
    subprocess.run([OBJCOPY, "-O", "binary", "-j", sec_name, e_path, b_path], check=True)
    return open(b_path, "rb").read()


def assemble_thumb(asm_body, base_va, defsyms=None):
    """Assemble a Thumb-2 snippet at base_va with optional --defsym dict -> raw bytes."""
    src = (
        ".syntax unified\n"
        ".arch armv7-a\n"
        ".thumb\n"
        ".section .text.patch, \"ax\", %progbits\n"
        ".global _patch_start\n"
        ".thumb_func\n"
        "_patch_start:\n"
        + asm_body + "\n"
    )
    with tempfile.TemporaryDirectory() as td:
        s_path = os.path.join(td, "p.S")
        o_path = os.path.join(td, "p.o")
        with open(s_path, "w") as f:
            f.write(src)
        subprocess.run([AS, "-mcpu=cortex-a9", "-mthumb", s_path, "-o", o_path], check=True)
        return _link_section(o_path, ".text.patch", "_patch_start", base_va, defsyms, td)


def assemble_cave_file(s_path, base_va, defsyms=None):
    """Assemble and link a cave .S file at base_va -> raw bytes, asserting zero external relocs."""
    with tempfile.TemporaryDirectory() as td:
        o_path = os.path.join(td, "cave.o")
        subprocess.run([AS, "-mcpu=cortex-a9", "-mthumb", s_path, "-o", o_path], check=True)
        return _link_section(o_path, ".text.cave", "_cave_start", base_va, defsyms, td)


def disasm_thumb(buf, base_va):
    with tempfile.NamedTemporaryFile(suffix=".bin") as f:
        f.write(buf)
        f.flush()
        out = subprocess.check_output(
            [OBJDUMP, "-D", "-b", "binary", "-m", "arm", "-M", "force-thumb",
             f"--adjust-vma=0x{base_va:x}", f.name],
            text=True,
        )
    return "\n".join(out.splitlines()[7:])


def parse_elf_phdrs(data):
    assert data[:4] == b"\x7fELF" and data[4] == 1 and data[5] == 1
    e_phoff, e_shoff = struct.unpack_from("<II", data, 0x1c)
    e_phentsize, e_phnum, _, e_shnum = struct.unpack_from("<HHHH", data, 0x2a)
    assert e_shnum == 0 and e_shoff == 0, "Expected sectionless SCE ELF"
    phdrs = []
    for i in range(e_phnum):
        p = list(struct.unpack_from("<8I", data, e_phoff + i * e_phentsize))
        # [p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, p_align]
        phdrs.append(p)
    return e_phoff, e_phentsize, phdrs


def decode_sce_reloc_offsets(data, phdrs):
    """Return set of (patch_seg, offset_in_seg) for every PT_SCE_RELA (0x60000000) entry."""
    reloc_sites = set()
    for p in phdrs:
        if p[0] != 0x60000000:
            continue
        blob = data[p[1]:p[1] + p[4]]
        pos = 0
        patch_seg = 0
        offset = 0
        type1 = 0
        type2 = 0
        while pos < len(blob):
            h, = struct.unpack_from("<I", blob, pos)
            form = h & 0xf
            if form in (0, 1):
                if form == 0:
                    _, offset = struct.unpack_from("<II", blob, pos + 4)
                    step = 12
                else:
                    w1, = struct.unpack_from("<I", blob, pos + 4)
                    offset = (h >> 20) | ((w1 & 0x3ff) << 12)
                    step = 8
                type1 = (h >> 8) & 0xff
                patch_seg = (h >> 16) & 0xf
                reloc_sites.add((patch_seg, offset))
                if form == 0:
                    type2 = (h >> 20) & 0x7f
                    if type2 != 0:
                        reloc_sites.add((patch_seg, offset + (h >> 27)))
                else:
                    type2 = 0
            elif form == 2:
                offset += h >> 16
                type1 = (h >> 8) & 0xff
                type2 = 0
                reloc_sites.add((patch_seg, offset))
                step = 8
            elif form == 3:
                d1 = (h >> 9) & 0x3ffff
                offset += d1
                reloc_sites.add((patch_seg, offset))
                reloc_sites.add((patch_seg, offset + (h >> 27)))
                type1, type2 = (0x2b, 0x2c) if (h & 0x100) == 0 else (0x2f, 0x30)
                step = 8
            elif form == 4:
                d1 = (h >> 4) & 0x7fffff
                offset += d1
                reloc_sites.add((patch_seg, offset))
                reloc_sites.add((patch_seg, offset + (h >> 27)))
                step = 4
            elif form == 5:
                d1 = (h >> 4) & 0x1ff
                d2 = (h >> 13) & 0x1f
                d3 = (h >> 18) & 0x1ff
                d4 = h >> 27
                offset += d1
                reloc_sites.add((patch_seg, offset))
                reloc_sites.add((patch_seg, offset + d2))
                offset += d3
                reloc_sites.add((patch_seg, offset))
                reloc_sites.add((patch_seg, offset + d4))
                step = 4
            elif form == 6:
                offset += h >> 4
                reloc_sites.add((patch_seg, offset))
                type1, type2 = 2, 0
                step = 4
            elif form in (7, 8, 9):
                width = (0x1e2 >> (27 - form * 3)) & 7
                mask = (1 << width) - 1
                bits = h >> 4
                while bits:
                    d1 = bits & mask
                    offset += d1 * 4
                    reloc_sites.add((patch_seg, offset))
                    bits >>= width
                type1 = 2
                step = 4
            else:
                raise ValueError(f"Unknown SCE reloc form {form} at pos {pos:#x}")
            pos += step
    return reloc_sites


def check_no_reloc_overlap(name, reloc_sites, seg0_va, patches):
    """Assert no patched byte [va, va+len) overlaps a 4-byte relocation in seg0."""
    for va, orig, _ in patches:
        off = va - seg0_va
        end = off + len(orig)
        for seg, r_off in reloc_sites:
            if seg != 0:
                continue
            if not (end <= r_off or off >= r_off + 4):
                raise RuntimeError(
                    f"{name}: patch at {va:#x}..{va+len(orig):#x} overlaps PT_SCE_RELA at seg0+{r_off:#x}!"
                )


def patch_bytes_checked(buf, base_off, base_va, patches, name):
    for va, expected, replacement in patches:
        assert len(expected) == len(replacement), (
            f"{name}@{va:#x}: len mismatch {len(expected)} vs {len(replacement)}"
        )
        off = base_off + (va - base_va)
        actual = bytes(buf[off:off + len(expected)])
        if actual != expected:
            raise RuntimeError(
                f"{name}@{va:#x} (file {off:#x}): expected {expected.hex()}, got {actual.hex()}"
            )
        buf[off:off + len(replacement)] = replacement


def append_seg0_cave(buf, cave_va, cave_bytes, name):
    e_phoff, e_phentsize, phdrs = parse_elf_phdrs(buf)
    seg0 = phdrs[0]
    seg1 = phdrs[1]
    assert seg0[0] == 1 and seg1[0] == 1
    seg0_end_va = seg0[2] + seg0[4]
    assert cave_va >= seg0_end_va and (cave_va & 0xf) == 0, (
        f"{name}: bad cave_va {cave_va:#x} (seg0 ends {seg0_end_va:#x})"
    )
    new_seg0_end_va = cave_va + len(cave_bytes)
    assert new_seg0_end_va <= seg1[2], (
        f"{name}: cave overflows seg1 VA ({new_seg0_end_va:#x} > {seg1[2]:#x})"
    )

    new_seg0_filesz = new_seg0_end_va - seg0[2]
    old_seg1_off = seg1[1]
    new_seg1_off = align_up(seg0[1] + new_seg0_filesz, 0x40)
    delta = new_seg1_off - old_seg1_off
    if delta > 0:
        buf[old_seg1_off:old_seg1_off] = b"\x00" * delta
        for i in range(1, len(phdrs)):
            phdrs[i][1] += delta

    cave_file_off = seg0[1] + (cave_va - seg0[2])
    # Zero gap between original seg0 end and cave_va, then write cave
    gap_start = seg0[1] + seg0[4]
    buf[gap_start:cave_file_off] = b"\x00" * (cave_file_off - gap_start)
    buf[cave_file_off:cave_file_off + len(cave_bytes)] = cave_bytes

    seg0[4] = new_seg0_filesz
    seg0[5] = new_seg0_filesz
    for i, p in enumerate(phdrs):
        struct.pack_into("<8I", buf, e_phoff + i * e_phentsize, *p)

    print(
        f"  [{name}] appended {len(cave_bytes)}B cave at {cave_va:#x}..{new_seg0_end_va:#x} "
        f"(slack left: {seg1[2] - new_seg0_end_va}B, file delta: +{delta:#x})"
    )


def append_sce_relocs_form0(buf, entries, name):
    """Append form=0 PT_SCE_RELA entries [(symseg, type1, patchseg, addend, offset), ...]."""
    e_phoff, e_phentsize, phdrs = parse_elf_phdrs(buf)
    rel_idx = None
    for i, p in enumerate(phdrs):
        if p[0] == 0x60000000 and p[4] > 0:
            rel_idx = i
            break
    assert rel_idx is not None, f"{name}: no non-empty PT_SCE_RELA segment"

    blob = bytearray()
    for symseg, type1, patchseg, addend, offset in entries:
        h = ((symseg & 0xf) << 4) | ((type1 & 0xff) << 8) | ((patchseg & 0xf) << 16)
        blob += struct.pack("<III", h, addend, offset)

    ins_off = phdrs[rel_idx][1] + phdrs[rel_idx][4]
    buf[ins_off:ins_off] = blob
    phdrs[rel_idx][4] += len(blob)
    for i in range(len(phdrs)):
        if i != rel_idx and phdrs[i][1] >= ins_off and phdrs[i][4] > 0:
            phdrs[i][1] += len(blob)
    for i, p in enumerate(phdrs):
        struct.pack_into("<8I", buf, e_phoff + i * e_phentsize, *p)

    # Re-decode to verify the full PT_SCE_RELA stream parses cleanly
    decoded = decode_sce_reloc_offsets(buf, phdrs)
    for _, _, patchseg, _, offset in entries:
        assert (patchseg, offset) in decoded, (
            f"{name}: appended reloc ({patchseg}, {offset:#x}) failed verification"
        )
    print(f"  [{name}] appended {len(entries)} form=0 PT_SCE_RELA entries (+{len(blob)}B)")


def pack_fself(elf_path, out_skprx, like_skprx):
    subprocess.run(
        ["python3", MKFSELF, "--like", like_skprx, "--no-compress", elf_path, out_skprx],
        check=True,
    )


# ==============================================================================
# 1. nsbl*.bin (24 MiB or 26 MiB KD partition + overlay/fSELF hooks at 0x51200000)
# ==============================================================================
def build_nsbl(kd_mb, out_name):
    kd_bytes = kd_mb * 0x100000
    print(f"\n=== Patching {out_name} (KD = {kd_mb} MiB = {kd_bytes:#x}) ===")
    src = os.path.join(FW_DIR, "slb2/dec/nsbl.bin")
    raw = bytearray(open(src, "rb").read())
    assert len(raw) == 0x28088, f"Unexpected nsbl.bin size {len(raw):#x}"

    base = 0x51000000
    hooks = 0x51200000
    patches = [
        (0x510010ee, bytes.fromhex("1bf06ffb"),
         assemble_thumb("bl target", 0x510010ee, {"target": (hooks + 0x00) | 1})),
        (0x510017d4, bytes.fromhex("30b546f2f444"),
         assemble_thumb("b.w target; nop", 0x510017d4, {"target": (hooks + 0x04) | 1})),
        (0x510018a8, bytes.fromhex("08b540f21c53"),
         assemble_thumb("b.w target; nop", 0x510018a8, {"target": (hooks + 0x08) | 1})),
        (0x510018e0, bytes.fromhex("08b540f21c53"),
         assemble_thumb("b.w target; nop", 0x510018e0, {"target": (hooks + 0x0c) | 1})),
        (0x51001900, bytes.fromhex("10b540f21c54"),
         assemble_thumb("b.w target; nop", 0x51001900, {"target": (hooks + 0x10) | 1})),
        (0x51016ea4, bytes.fromhex("01282de9f041"),
         assemble_thumb("b.w target; nop", 0x51016ea4, {"target": (hooks + 0x14) | 1})),
        (0x51016f94, bytes.fromhex("012838b5"),
         assemble_thumb("b.w target", 0x51016f94, {"target": (hooks + 0x18) | 1})),
        (0x51016fd0, bytes.fromhex("01282de9f041"),
         assemble_thumb("b.w target; nop", 0x51016fd0, {"target": (hooks + 0x1c) | 1})),
        # Shrink ScePhyMemPartKD from 36/32 MiB -> kd_mb MiB
        # 5100d036: movhi.w fp, #0x2400000 -> #kd_bytes (inside `it hi`)
        (0x5100d036, bytes.fromhex("4ff0107b"), assemble_thumb(f"mov.w fp, #{kd_bytes:#x}", 0x5100d036)),
        # 5100d1be: moveq.w fp, #0x2400000 -> #kd_bytes (inside `ite eq`)
        (0x5100d1be, bytes.fromhex("4ff0107b"), assemble_thumb(f"mov.w fp, #{kd_bytes:#x}", 0x5100d1be)),
        # 5100d1c2: movne.w fp, #0x2000000 -> #kd_bytes (inside `ite eq`)
        (0x5100d1c2, bytes.fromhex("4ff0007b"), assemble_thumb(f"mov.w fp, #{kd_bytes:#x}", 0x5100d1c2)),
    ]
    patch_bytes_checked(raw, 0, base, patches, out_name)

    out_nsbl = os.path.join(OUT_DIR, out_name)
    assert len(raw) <= GAMEOS_MAX_NSBL_SIZE
    open(out_nsbl, "wb").write(raw)

    print(f"  -- {out_name} KD size ({kd_mb} MiB = {kd_bytes:#x}) --")
    print(disasm_thumb(raw[0x5100d032 - base:0x5100d03e - base], 0x5100d032))
    print(disasm_thumb(raw[0x5100d1ba - base:0x5100d1c8 - base], 0x5100d1ba))
    print(f"  -> wrote {out_nsbl} ({len(raw)} bytes)")


# ==============================================================================
# 1b. sysmem.elf -> sysmem.skprx (Linear 128M CDRAM + 368M Uncache + 4M/16M Align)
# ==============================================================================
def build_sysmem():
    print("\n=== Patching sysmem.elf (Linear CDRAM + 368M UserUncache + 4M/16M Superpages) ===")
    src = os.path.join(FW_DIR, "elf/os0/kd/sysmem.elf")
    buf = bytearray(open(src, "rb").read())
    _, _, phdrs = parse_elf_phdrs(buf)
    relocs = decode_sce_reloc_offsets(buf, phdrs)
    seg0_off, seg0_va = phdrs[0][1], phdrs[0][2]
    cave_va = 0x8102f280

    cave = assemble_cave_file(
        os.path.join(CAVES_DIR, "sysmem_cave.S"),
        cave_va,
        defsyms={
            "sysmem_va_alloc_orig":    0x8100b76c | 1,
            "sysmem_phy1m_alloc_orig": 0x8100dd48 | 1,
            "sysmem_cdram_alloc_orig": 0x8100ec1c | 1,
        },
    )

    code_patches = [
        # MemBlockCdramPbase (user): pa = va - 0x40000000 (va + 0xc0000000)
        (0x8100a806,
         bytes.fromhex("b5f1c24f" "2cbf" "05f13f45" "05f14745"),
         assemble_thumb("add.w r5, r5, #0xc0000000; nop; nop; nop; nop; nop", 0x8100a806)),
        # MemBlockCdramPbase (kernel): pa = va (0x20000000..0x27FFFFFF)
        (0x8100a816,
         bytes.fromhex("b5f1045f" "2cbf" "05f17f45" "05f1e065"),
         assemble_thumb("nop; nop; nop; nop; nop; nop; nop", 0x8100a816)),
        # MemBlockCdramPhyToVir (kernel): va = pa
        (0x8100b904,
         bytes.fromhex("b3f11c5f" "2cbf" "03f17942" "03f18072"),
         assemble_thumb("mov r2, r3; nop; nop; nop; nop; nop; nop", 0x8100b904)),
        # MemBlockCdramPhyToVir (user): va = pa + 0x40000000 (0x60000000..0x67FFFFFF)
        (0x8100bafc,
         bytes.fromhex("b3f11c5f" "2cbf" "03f16452" "03f18242"),
         assemble_thumb("add.w r2, r3, #0x40000000; nop; nop; nop; nop; nop", 0x8100bafc)),
        # MemBlockCdramVirToPhy (kernel): pa = va (preserve ldr r1, [r4, #40])
        (0x8100bb90,
         bytes.fromhex("b3f1045f" "a16a" "2cbf" "03f17f43" "03f1e063"),
         assemble_thumb("ldr r1, [r4, #40]; nop; nop; nop; nop; nop; nop; nop", 0x8100bb90)),
        # MemBlockCdramVirToPhy (user): pa = va - 0x40000000 (preserve ldr r1, [r4, #40])
        (0x8100bbe6,
         bytes.fromhex("b3f1c24f" "a16a" "2cbf" "03f13f43" "03f14743"),
         assemble_thumb("ldr r1, [r4, #40]; add.w r3, r3, #0xc0000000; nop; nop; nop; nop; nop", 0x8100bbe6)),
        # Hook 1: PartitionAllocMemBlockCoreByCommandRaw -> promote domain-0 >=4M/16M VA alignment
        (0x8100bb12,
         bytes.fromhex("fff72bfe"),
         assemble_thumb("bl target", 0x8100bb12, {"target": (cave_va + 0x00) | 1})),
        # Hook 2a: PhyMemPartAllocPhyPageBuddyRaw buddy 1M refill -> allocate from low end (0x11)
        # so the 512 MiB-aligned top end (0x60000000 down) stays unfragmented for 4M/16M superblocks
        (0x8100e0a6,
         bytes.fromhex("1322"),
         bytes.fromhex("1122")),
        # Hook 2b: PhyMemPartAllocPhyPageBuddyRaw >=1M direct alloc -> 16M/4M top-down aligned PA carve
        (0x8100e0f4,
         bytes.fromhex("fff728fe"),
         assemble_thumb("bl target", 0x8100e0f4, {"target": (cave_va + 0x04) | 1})),
        # Hook 3: PartitionAllocMemBlockCdram -> promote >=4M/16M CDRAM alignment (aligns PA+VA)
        (0x8100b8c2,
         bytes.fromhex("03f0abf9"),
         assemble_thumb("bl target", 0x8100b8c2, {"target": (cave_va + 0x08) | 1})),
    ]

    # s_userPartitions[] (0x810289C0): reclaim upper 112 MiB of unused
    # SceKernelUserCDialogNC into SceKernelUserUncache within SGX543 Heap 20
    # [0x68000000, 0x80000000) while preserving stock partition ordering
    # (TinyPartitionInitRaw requires 16 MiB alignment on vbase and size >= 16 MiB).
    cdialog_vbase_off = seg0_off + 0x81028a88 - seg0_va
    cdialog_vbase = struct.unpack("<I", buf[cdialog_vbase_off:cdialog_vbase_off + 4])[0]
    if cdialog_vbase != 0x68000000:
        raise RuntimeError(
            f"sysmem.elf @ 0x81028a88: expected SceKernelUserCDialogNC vbase 0x68000000, "
            f"got 0x{cdialog_vbase:08x}"
        )

    data_patches = [
        # [4] SceKernelUserUncache:    0x70000000 (256 MiB) -> 0x69000000 (368 MiB)
        (0x81028a48,
         struct.pack("<II", 0x70000000, 0x10000000),
         struct.pack("<II", 0x69000000, 0x17000000)),
        # [6] SceKernelUserCDialogNC:  0x68000000 (128 MiB) -> 0x68000000 ( 16 MiB, vbase untouched)
        (0x81028a8c,
         struct.pack("<I", 0x08000000),
         struct.pack("<I", 0x01000000)),
    ]

    all_patches = code_patches + data_patches
    check_no_reloc_overlap("sysmem.elf", relocs, seg0_va, all_patches)
    patch_bytes_checked(buf, seg0_off, seg0_va, all_patches, "sysmem.elf")
    append_seg0_cave(buf, cave_va, cave, "sysmem")

    elf_out = os.path.join(OUT_DIR, "sysmem.elf")
    skprx_out = os.path.join(OUT_DIR, "sysmem.skprx")
    open(elf_out, "wb").write(buf)
    pack_fself(elf_out, skprx_out, os.path.join(FW_DIR, "fs/os0/kd/sysmem.skprx"))

    for va, _, rep in code_patches:
        print(disasm_thumb(buf[seg0_off + va - seg0_va:seg0_off + va - seg0_va + len(rep)], va))
    for name, va in (("SceKernelUserUncache", 0x81028a48), ("SceKernelUserCDialogNC", 0x81028a88)):
        off = seg0_off + va - seg0_va
        vbase, sz = struct.unpack("<II", buf[off:off + 8])
        print(f"  0x{va:08x} {name}: vbase=0x{vbase:08x} size=0x{sz:08x} ({sz // (1024 * 1024)} MiB)")
    return skprx_out


# ==============================================================================
# 1c. acmgr.elf -> acmgr.skprx (Allow user threads read/stat on FAT attrs 6/7)
# ==============================================================================
def build_acmgr():
    print("\n=== Patching acmgr.elf (SceSblACMgr FAT attr 6/7 user read access) ===")
    src = os.path.join(FW_DIR, "elf/os0/kd/acmgr.elf")
    buf = bytearray(open(src, "rb").read())
    _, _, phdrs = parse_elf_phdrs(buf)
    relocs = decode_sce_reloc_offsets(buf, phdrs)
    seg0_off, seg0_va = phdrs[0][1], phdrs[0][2]

    patches = [
        # fatfsUserPermissions[6..7] (0x8100284c..0x81002853): 0x0, 0x0 -> 0x1, 0x1 (VFS_AC_MODE_READ)
        # Allows user processes (0x10/0x20) to stat/read/load files such as ur0:data/libshacccg.suprx
        # carrying kernel/system FAT attributes 6 (0x0006) or 7 (0x0004) while keeping write denied.
        (0x8100284c,
         struct.pack("<2I", 0x0, 0x0),
         struct.pack("<2I", 0x1, 0x1)),
    ]
    check_no_reloc_overlap("acmgr.elf", relocs, seg0_va, patches)
    patch_bytes_checked(buf, seg0_off, seg0_va, patches, "acmgr.elf")

    elf_out = os.path.join(OUT_DIR, "acmgr.elf")
    skprx_out = os.path.join(OUT_DIR, "acmgr.skprx")
    open(elf_out, "wb").write(buf)
    pack_fself(elf_out, skprx_out, os.path.join(FW_DIR, "fs/os0/kd/acmgr.skprx"))

    tbl = struct.unpack_from("<8I", buf, seg0_off + (0x81002834 - seg0_va))
    print(f"  fatfsUserPermissions = {[hex(x) for x in tbl]}")
    print(f"  -> wrote {skprx_out} ({os.path.getsize(skprx_out)} bytes)")
    return skprx_out


# ==============================================================================
# 2. authmgr.elf -> authmgr.skprx
# ==============================================================================
def build_authmgr():
    print("\n=== Patching authmgr.elf ===")
    src = os.path.join(FW_DIR, "elf/os0/kd/authmgr.elf")
    buf = bytearray(open(src, "rb").read())
    _, _, phdrs = parse_elf_phdrs(buf)
    relocs = decode_sce_reloc_offsets(buf, phdrs)
    seg0_off, seg0_va = phdrs[0][1], phdrs[0][2]
    cave_va = 0x81001910

    cave = assemble_cave_file(
        os.path.join(CAVES_DIR, "authmgr_cave.S"),
        cave_va,
        defsyms={
            "authhdr_ret0":             0x81000888 | 1,
            "authmgr_v2p":              0x810000e8 | 1,  # Thumb function
            "authhdr_cont":             0x810007f0 | 1,
            "authmgr_send_packet_core": 0x81000240 | 1,  # Thumb function
            "authmgr_memset":           0x81000e60,      # ARM import stub
            "authmgr_memcpy":           0x81000e70,      # ARM import stub
            "setup_cont":               0x81000978 | 1,
            "authseg_cont":             0x810009d2 | 1,
        },
    )

    patches = [
        (0x810007e8, bytes.fromhex("40465146fff77cfc"),
         assemble_thumb("b.w target; nop; nop", 0x810007e8, {"target": (cave_va + 0x00) | 1})),
        (0x81000854, bytes.fromhex("fff7f4fc"),
         assemble_thumb("bl target", 0x81000854, {"target": (cave_va + 0x0c) | 1})),
        (0x81000972, bytes.fromhex("204600f074ea"),
         assemble_thumb("b.w target; nop", 0x81000972, {"target": (cave_va + 0x04) | 1})),
        (0x810009cc, bytes.fromhex("3f3626f03f06"),
         assemble_thumb("b.w target; nop", 0x810009cc, {"target": (cave_va + 0x08) | 1})),
    ]
    check_no_reloc_overlap("authmgr.elf", relocs, seg0_va, patches)
    patch_bytes_checked(buf, seg0_off, seg0_va, patches, "authmgr.elf")
    append_seg0_cave(buf, cave_va, cave, "authmgr.elf")

    elf_out = os.path.join(OUT_DIR, "authmgr.elf")
    skprx_out = os.path.join(OUT_DIR, "authmgr.skprx")
    open(elf_out, "wb").write(buf)
    pack_fself(elf_out, skprx_out, os.path.join(FW_DIR, "fs/os0/kd/authmgr.skprx"))

    for va, _, rep in patches:
        print(disasm_thumb(buf[seg0_off + va - seg0_va:seg0_off + va - seg0_va + len(rep)], va))
    print("  -- authmgr cave (key branches) --")
    for line in disasm_thumb(cave, cave_va).splitlines():
        if any(tok in line for tok in ("b.w", "bl\t", "blx\t", "adr.w")):
            print("  " + line)
    return skprx_out


# ==============================================================================
# 3. sdif.elf -> sdif.skprx
# ==============================================================================
def build_sdif():
    print("\n=== Patching sdif.elf ===")
    src = os.path.join(FW_DIR, "elf/os0/kd/sdif.elf")
    buf = bytearray(open(src, "rb").read())
    _, _, phdrs = parse_elf_phdrs(buf)
    relocs = decode_sce_reloc_offsets(buf, phdrs)
    seg0_off, seg0_va = phdrs[0][1], phdrs[0][2]
    cave_va = 0x8100bce0

    cave = assemble_cave_file(
        os.path.join(CAVES_DIR, "sdif_cave.S"),
        cave_va,
        defsyms={"sdif_orig_cont": 0x81003e86 | 1},
    )

    patches = [
        (0x81003e7c, bytes.fromhex("002a18bf00282de9f04f"),
         assemble_thumb("b.w target; nop; nop; nop", 0x81003e7c, {"target": cave_va | 1})),
    ]
    check_no_reloc_overlap("sdif.elf", relocs, seg0_va, patches)
    patch_bytes_checked(buf, seg0_off, seg0_va, patches, "sdif.elf")
    append_seg0_cave(buf, cave_va, cave, "sdif.elf")

    elf_out = os.path.join(OUT_DIR, "sdif.elf")
    skprx_out = os.path.join(OUT_DIR, "sdif.skprx")
    open(elf_out, "wb").write(buf)
    pack_fself(elf_out, skprx_out, os.path.join(FW_DIR, "fs/os0/kd/sdif.skprx"))

    for va, _, rep in patches:
        print(disasm_thumb(buf[seg0_off + va - seg0_va:seg0_off + va - seg0_va + len(rep)], va))
    for line in disasm_thumb(cave, cave_va).splitlines():
        if "b.w" in line or "stmdb" in line:
            print("  " + line)
    return skprx_out


# ==============================================================================
# 4. sdstor.elf -> sdstor.skprx
# ==============================================================================
def build_sdstor():
    print("\n=== Patching sdstor.elf ===")
    src = os.path.join(FW_DIR, "elf/os0/kd/sdstor.elf")
    buf = bytearray(open(src, "rb").read())
    _, _, phdrs = parse_elf_phdrs(buf)
    relocs = decode_sce_reloc_offsets(buf, phdrs)
    seg0_off, seg0_va = phdrs[0][1], phdrs[0][2]

    patches = [
        (0x810012fc, bytes.fromhex("3ff4c3ae"), assemble_thumb("nop; nop", 0x810012fc)),
        (0x8100249e, bytes.fromhex("9ad0"),     assemble_thumb("nop",      0x8100249e)),
        (0x81002946, bytes.fromhex("3ff479af"), assemble_thumb("nop; nop", 0x81002946)),
    ]
    check_no_reloc_overlap("sdstor.elf", relocs, seg0_va, patches)
    patch_bytes_checked(buf, seg0_off, seg0_va, patches, "sdstor.elf")

    elf_out = os.path.join(OUT_DIR, "sdstor.elf")
    skprx_out = os.path.join(OUT_DIR, "sdstor.skprx")
    open(elf_out, "wb").write(buf)
    pack_fself(elf_out, skprx_out, os.path.join(FW_DIR, "fs/os0/kd/sdstor.skprx"))

    for va, _, rep in patches:
        print(disasm_thumb(buf[seg0_off + va - seg0_va:seg0_off + va - seg0_va + len(rep)], va))
    return skprx_out


# ==============================================================================
# 5. sysstatemgr.elf -> sysstatemgr*.skprx
# ==============================================================================
def build_sysstatemgr(cfg_path, out_stem):
    print(f"\n=== Patching sysstatemgr.elf -> {out_stem}.skprx ({cfg_path}) ===")
    cfg_bytes = cfg_path.encode("ascii") + b"\x00"
    assert len(cfg_bytes) <= 26, f"Config path too long ({len(cfg_bytes)} > 26): {cfg_path}"

    src = os.path.join(FW_DIR, "elf/os0/kd/sysstatemgr.elf")
    buf = bytearray(open(src, "rb").read())
    _, _, phdrs = parse_elf_phdrs(buf)
    relocs = decode_sce_reloc_offsets(buf, phdrs)
    seg0_off, seg0_va = phdrs[0][1], phdrs[0][2]

    dolce_slot = cfg_bytes.ljust(27, b"\x00")
    vita_slot = cfg_bytes.ljust(26, b"\x00")

    patches = [
        # Skip mounting os0:kd/bootimage.skprx (-3.04 MiB KD boot peak)
        # 8100007a: cbnz r0, 0x81000086 -> b.n 0x81000086
        (0x8100007a, bytes.fromhex("20b9"),
         assemble_thumb("b.n target", 0x8100007a, {"target": 0x81000086 | 1})),
        # SceSysstatemgrReserved: 0x180000 -> 0x1000 (+1.5 MiB KD)
        (0x810000f2, bytes.fromhex("4ff4c013"), assemble_thumb("mov.w r3, #0x1000", 0x810000f2)),
        # Config open retries: 7 -> 30 (~6 seconds while exfatfs mounts ur0:)
        (0x81000d70, bytes.fromhex("0725"),     assemble_thumb("movs r5, #30", 0x81000d70)),
        # Retry ANY open error (not only 0x8009000a host0)
        (0x81000d9a, bytes.fromhex("40f0f280"), assemble_thumb("nop; nop", 0x81000d9a)),
        # Allow plaintext psp2config.txt without QAF flag
        (0x81000e2c, bytes.fromhex("40b1"),     assemble_thumb("nop", 0x81000e2c)),
        # Config path strings (vita & dolce)
        (0x810023c0, b"os0:psp2config_dolce.skprx\x00", dolce_slot),
        (0x810023db, b"os0:psp2config_vita.skprx\x00",  vita_slot),
    ]
    check_no_reloc_overlap(out_stem, relocs, seg0_va, patches)
    patch_bytes_checked(buf, seg0_off, seg0_va, patches, out_stem)

    elf_out = os.path.join(OUT_DIR, f"{out_stem}.elf")
    skprx_out = os.path.join(OUT_DIR, f"{out_stem}.skprx")
    open(elf_out, "wb").write(buf)
    pack_fself(elf_out, skprx_out, os.path.join(FW_DIR, "fs/os0/kd/sysstatemgr.skprx"))

    print("  strings:", repr(bytes(buf[seg0_off + 0x23c0:seg0_off + 0x23f5])))
    return skprx_out


# ==============================================================================
# 6. processmgr.elf -> processmgr*.skprx (Profile-parameterized LPDDR2 + 128M CDRAM)
#    All profiles allocate 2 MiB Shared, 1 MiB CDialog, 0 MiB Shell (aliased),
#    128 MiB CDRAM (Shell CDRAM aliased), and give all remaining LPDDR2 to Game:
#      Default         (24M KD,  1M PhyCont): 482 MiB Game @ 0x41E00000
#      Venezia         (24M KD, 26M PhyCont): 457 MiB Game @ 0x43700000
#      Networking      (26M KD,  1M PhyCont): 480 MiB Game @ 0x42000000
#      Venezia + Net   (26M KD, 26M PhyCont): 455 MiB Game @ 0x43900000
# ==============================================================================
def build_processmgr(kd_mb, phycont_mb, out_stem):
    kd_end = 0x40200000 + kd_mb * 0x100000
    phycont_sz = phycont_mb * 0x100000
    shared_off = phycont_sz
    shared_sz = 0x200000
    cdialog_off = shared_off + shared_sz
    cdialog_sz = 0x100000
    game_base = kd_end + cdialog_off + cdialog_sz
    game_sz = 0x60000000 - game_base
    game_mb = game_sz >> 20
    assert (game_base & 0xffff) == 0 and (game_sz & 0xffff) == 0

    print(
        f"\n=== Patching processmgr.elf -> {out_stem}.skprx "
        f"({game_mb}M Main @ {game_base:#x}, {phycont_mb}M PhyCont, {kd_mb}M KD, 128M CDRAM) ==="
    )
    src = os.path.join(FW_DIR, "elf/os0/kd/processmgr.elf")
    buf = bytearray(open(src, "rb").read())
    _, _, phdrs = parse_elf_phdrs(buf)
    relocs = decode_sce_reloc_offsets(buf, phdrs)
    seg0_off, seg0_va = phdrs[0][1], phdrs[0][2]
    seg1_va, seg1_memsz = phdrs[1][2], phdrs[1][5]
    assert seg1_va <= 0x8100ef64 and 0x8100ef88 < seg1_va + seg1_memsz, (
        f"g_shellPart/g_gameCDialogPart not in same seg1 ({seg1_va:#x}+{seg1_memsz:#x})"
    )
    cave_va = 0x8100c190

    cave = assemble_cave_file(os.path.join(CAVES_DIR, "processmgr_cave.S"), cave_va)

    patches = [
        # PhyCont size
        (0x8100812c, bytes.fromhex("4ff0d073"),
         assemble_thumb(f"mov.w r3, #{phycont_sz:#x}", 0x8100812c)),
        # Shared base = r5 + shared_off, size = 2 MiB
        (0x81008152, bytes.fromhex("05f1d072"),
         assemble_thumb(f"add.w r2, r5, #{shared_off:#x}", 0x81008152)),
        (0x81008156, bytes.fromhex("4ff40003"),
         assemble_thumb(f"mov.w r3, #{shared_sz:#x}", 0x81008156)),
        # GameCDialog base = r5 + cdialog_off, size = 1 MiB
        (0x8100817c, bytes.fromhex("05f10872"),
         assemble_thumb(f"add.w r2, r5, #{cdialog_off:#x}", 0x8100817c)),
        (0x81008180, bytes.fromhex("4ff41003"),
         assemble_thumb(f"mov.w r3, #{cdialog_sz:#x}", 0x81008180)),
        # Skip Shell creation: alias g_shellPart = g_gameCDialogPart (0 MiB)
        (0x810081d8, bytes.fromhex("fff7f8f9"),
         assemble_thumb("bl target", 0x810081d8, {"target": (cave_va + 0x04) | 1})),
        # Game Main size & base (fills up to 0x60000000)
        (0x81008208, bytes.fromhex("002814bf4ff000534ff08053"),
         assemble_thumb(
             f"movs r3, #0; movt r3, #{game_sz >> 16:#x}; movs r2, #0; nop; nop",
             0x81008208)),
        (0x81008224, bytes.fromhex("4ff0a042"),
         assemble_thumb(f"movt r2, #{game_base >> 16:#x}", 0x81008224)),
        # Skip ShellCdram creation (set r0 = 0 and branch to cmp r0, #0 at 0x8100827a)
        (0x8100826e, bytes.fromhex("4ff01c524ff08073fff7a9f9"),
         assemble_thumb("movs r0, #0; b.n target; nop; nop; nop; nop", 0x8100826e, {"target": 0x8100827a | 1})),
        # GameCdram size: 0x7000000 (112 MiB) -> 0x8000000 (128 MiB at 0x20000000)
        (0x810082a2, bytes.fromhex("4ff0e063"),
         assemble_thumb("mov.w r3, #0x8000000", 0x810082a2)),
        # Call cave_alias_cdram to alias g_shellCdramPart = g_gameCdramPart + replay movs r0, #7; ldr r2, [r6, #0]
        (0x810082ae, bytes.fromhex("07203268"),
         assemble_thumb("bl target", 0x810082ae, {"target": (cave_va + 0x00) | 1})),
    ]
    check_no_reloc_overlap(out_stem, relocs, seg0_va, patches)
    patch_bytes_checked(buf, seg0_off, seg0_va, patches, out_stem)
    append_seg0_cave(buf, cave_va, cave, out_stem)

    elf_out = os.path.join(OUT_DIR, f"{out_stem}.elf")
    skprx_out = os.path.join(OUT_DIR, f"{out_stem}.skprx")
    open(elf_out, "wb").write(buf)
    pack_fself(elf_out, skprx_out, os.path.join(FW_DIR, "fs/os0/kd/processmgr.skprx"))
    return skprx_out


# ==============================================================================
# 6b. Extract 23 core stock drivers from bootimage -> build/patched/kd/*.skprx
#     (av_config, power, net_ps, and sysmodule_net are patched separately below.)
# ==============================================================================
KD_DRIVERS = [
    "clockgen", "idstorage", "ctrl", "touch", "motion",
    "codec_cx", "codec", "audio", "hpremote",
    "post_ss_mgr", "regmgr", "vnz_wrapper", "error", "npdrm",
    "ulobjmgr", "avcodec", "ngs", "gpu_es4", "gpuinit_es4",
    "fios2", "pfsmgr", "sysmodule", "vshbridge",
]

def extract_bootimage_kd():
    print(f"\n=== Extracting {len(KD_DRIVERS)} core stock drivers from bootimage -> build/patched/kd/ ===")
    kd_out = os.path.join(OUT_DIR, "kd")
    os.makedirs(kd_out, exist_ok=True)
    bi_like = os.path.join(FW_DIR, "fs/os0/kd/bootimage.skprx")
    tot = 0
    for stem in KD_DRIVERS:
        src_elf = os.path.join(FW_DIR, "elf/os0/kd/bootimage", f"{stem}.elf")
        assert os.path.exists(src_elf), f"Missing {src_elf}"
        dst_skprx = os.path.join(kd_out, f"{stem}.skprx")
        if (not os.path.exists(dst_skprx) or
                os.path.getmtime(dst_skprx) < os.path.getmtime(src_elf)):
            pack_fself(src_elf, dst_skprx, bi_like)
        tot += os.path.getsize(dst_skprx)
    print(f"  -> {len(KD_DRIVERS)} drivers ready in {kd_out} ({tot // 1024} KiB total)")


# ==============================================================================
# 6c-2. bootimage/power.elf -> kd/power.skprx (Max OC: 500 / 222 / 222 / 166 MHz)
#       Locks hardware clocks at ARM 500 (494) MHz, BUS 222 MHz, GPU 222 MHz,
#       GPU XBAR 166 MHz from boot and preserves them across process creation
#       and resume. Sets voltageIndex[9] = 1 (factory-fused 444 MHz rail) so
#       selector 9 never indexes uninitialized armVoltageTable[0].
# ==============================================================================
def build_power():
    print("\n=== Patching bootimage/power.elf (Max OC: ARM 500, BUS 222, GPU 222, XBAR 166 MHz) ===")
    src = os.path.join(FW_DIR, "elf/os0/kd/bootimage/power.elf")
    buf = bytearray(open(src, "rb").read())
    _, _, phdrs = parse_elf_phdrs(buf)
    relocs = decode_sce_reloc_offsets(buf, phdrs)
    seg0_off, seg0_va = phdrs[0][1], phdrs[0][2]
    cave_va = 0x8100a9a0

    cave = assemble_cave_file(
        os.path.join(CAVES_DIR, "power_cave.S"),
        cave_va,
        defsyms={
            "power_arm_apply": 0x81003048 | 1,
            "power_arm_inval": 0x81003168 | 1,
        },
    )

    patches = [
        # voltageIndex[9] (0x810098e9): 0 -> 1 (safe factory-fused 444 MHz ARM rail)
        (0x810098e9, b"\x00", b"\x01"),
        # scePowerSetArmClockFrequency (0x81003038): extend >444 ladder to selector 9 (500 MHz)
        (0x810030ee, bytes.fromhex("3bdc0e27a9e7"),
         assemble_thumb("b.w target; nop", 0x810030ee, {"target": cave_va | 1})),
        # Disable auto-clock-down for all ARM clocks >= 444 MHz (444 and 500 MHz)
        (0x810030a2, bytes.fromhex("46d0"),
         assemble_thumb("bge.n target", 0x810030a2, {"target": 0x81003132 | 1})),
        (0x810030a8, bytes.fromhex("4fd0"),
         assemble_thumb("bge.n target", 0x810030a8, {"target": 0x8100314a | 1})),
        (0x81003136, bytes.fromhex("b8d0"),
         assemble_thumb("bge.n target", 0x81003136, {"target": 0x810030aa | 1})),
        # ScePowerForDriver_86CB5218 & scePowerSetArmClockFrequencyForUser: cap 444 -> 500
        (0x81005098, bytes.fromhex("b3f5de7f"),
         assemble_thumb("cmp.w r3, #500", 0x81005098)),
        (0x81005146, bytes.fromhex("b3f5de7f"),
         assemble_thumb("cmp.w r3, #500", 0x81005146)),
        # scePowerSetGpuClockFrequencyForUser: bypass 166 MHz non-privileged cap -> allow 222 MHz
        (0x81005576, bytes.fromhex("10b9"),
         assemble_thumb("b.n target", 0x81005576, {"target": 0x8100557e | 1})),
        # powerInitializeClockRuntime: ARM = 500 MHz, XBAR = 166 MHz, GPU = 222 MHz
        (0x81003af6, bytes.fromhex("40f24d10"),
         assemble_thumb("movw r0, #500", 0x81003af6)),
        (0x81003b04, bytes.fromhex("b0bb6f242046"),
         assemble_thumb("movs r0, #166; movs r4, #222; nop", 0x81003b04)),
        # powerInitializeKernelProcessState: gpuLimitOverride = 1 (no brightness/WLAN throttle)
        (0x8100404e, bytes.fromhex("3cd14ff0000e"),
         assemble_thumb("nop; mov.w lr, #1", 0x8100404e)),
        # Kernel process node clocks: BUS=222 (existing lr), ARM=500, XBAR=166, GPU=222
        (0x8100407a, bytes.fromhex("6f21"),
         assemble_thumb("movs r1, #166", 0x8100407a)),
        (0x81004080, bytes.fromhex("40f24d16"),
         assemble_thumb("movw r6, #500", 0x81004080)),
        (0x8100408c, bytes.fromhex("c3e90c11"),
         assemble_thumb("strd r1, lr, [r3, #48]", 0x8100408c)),
        # powerCreateProcessState: skip powerBeginKernelClockReduction() so kernel node keeps max OC floor
        (0x81004c16, bytes.fromhex("67b3"),
         assemble_thumb("nop", 0x81004c16)),
        # Default per-process clock literal pools (BUS, ARM, XBAR, GPU) -> (222, 500, 166, 222)
        (0x81004cd8,
         struct.pack("<8I", 222, 333, 111, 0, 222, 333, 111, 111),
         struct.pack("<8I", 222, 500, 166, 222, 222, 500, 166, 222)),
    ]
    check_no_reloc_overlap("power.elf", relocs, seg0_va, patches)
    patch_bytes_checked(buf, seg0_off, seg0_va, patches, "power.elf")
    append_seg0_cave(buf, cave_va, cave, "power.elf")

    kd_out = os.path.join(OUT_DIR, "kd")
    os.makedirs(kd_out, exist_ok=True)
    elf_out = os.path.join(OUT_DIR, "power.elf")
    skprx_out = os.path.join(kd_out, "power.skprx")
    open(elf_out, "wb").write(buf)
    pack_fself(elf_out, skprx_out, os.path.join(FW_DIR, "fs/os0/kd/bootimage.skprx"))

    print("  -- power cave --")
    print(disasm_thumb(cave, cave_va))
    print(f"  -> wrote {skprx_out} ({os.path.getsize(skprx_out)} bytes)")
    return skprx_out


# ==============================================================================
# 6d. Networking profile modules:
#       - kd/net_ps.skprx         (SceNetPs + automatic lo0 127.0.0.1 bringup)
#       - kd/sysmodule_net.skprx  (redirects libnetctl.suprx -> ur0:gameos/us/)
#       - us/libnetctl.suprx      (offline-safe SceLibNetCtl without SceShell)
# ==============================================================================
def build_net_ps():
    print("\n=== Patching bootimage/net_ps.elf (SceNetPs + lo0 127.0.0.1 bringup) ===")
    src = os.path.join(FW_DIR, "elf/os0/kd/bootimage/net_ps.elf")
    buf = bytearray(open(src, "rb").read())
    _, _, phdrs = parse_elf_phdrs(buf)
    relocs = decode_sce_reloc_offsets(buf, phdrs)
    seg0_off, seg0_va = phdrs[0][1], phdrs[0][2]
    cave_va = 0x8102ded0

    cave = assemble_cave_file(
        os.path.join(CAVES_DIR, "net_ps_cave.S"),
        cave_va,
        defsyms={
            "net_ps_if_alloc_sadl": 0x8100ede4 | 1,
            "net_ps_in_control":    0x8101a438 | 1,
        },
    )

    patches = [
        # loopattach tail: bl if_alloc_sadl; pop {r3..r7, pc} -> b.w cave_lo0_init; nop
        (0x81010ac0, bytes.fromhex("fef790f9f8bd"),
         assemble_thumb("b.w target; nop", 0x81010ac0, {"target": cave_va | 1})),
        # in_pcbbind (in_pcb_sce.patch:93): bypass SCE reserved-port EACCES check
        # (ports <1024, 9293..9308, 40000..65535 fail on CEX without DIPSW_DEVELOPMENT_MODE)
        (0x8101b716, bytes.fromhex("0ef04ffd"),
         assemble_thumb("b.n target; nop", 0x8101b716, {"target": 0x8101b72c | 1})),
    ]
    check_no_reloc_overlap("net_ps.elf", relocs, seg0_va, patches)
    patch_bytes_checked(buf, seg0_off, seg0_va, patches, "net_ps.elf")
    append_seg0_cave(buf, cave_va, cave, "net_ps.elf")

    kd_out = os.path.join(OUT_DIR, "kd")
    os.makedirs(kd_out, exist_ok=True)
    elf_out = os.path.join(OUT_DIR, "net_ps.elf")
    skprx_out = os.path.join(kd_out, "net_ps.skprx")
    open(elf_out, "wb").write(buf)
    pack_fself(elf_out, skprx_out, os.path.join(FW_DIR, "fs/os0/kd/bootimage.skprx"))

    print("  -- net_ps cave --")
    print(disasm_thumb(cave, cave_va))
    print(f"  -> wrote {skprx_out} ({os.path.getsize(skprx_out)} bytes)")
    return skprx_out


def build_sysmodule_net():
    print("\n=== Patching bootimage/sysmodule.elf -> kd/sysmodule_net.skprx ===")
    src = os.path.join(FW_DIR, "elf/os0/kd/bootimage/sysmodule.elf")
    buf = bytearray(open(src, "rb").read())
    _, _, phdrs = parse_elf_phdrs(buf)
    relocs = decode_sce_reloc_offsets(buf, phdrs)
    seg0_off, seg0_va = phdrs[0][1], phdrs[0][2]
    cave_va = 0x81002d80

    cave = assemble_cave_file(
        os.path.join(CAVES_DIR, "sysmodule_net_cave.S"),
        cave_va,
        defsyms={"sysmod_memcpy": 0x81000e34},  # ARM import stub
    )

    patches = [
        # sysmoduleLoadLib: blx memcpy -> bl cave_netctl_path
        (0x8100003e, bytes.fromhex("00f0faee"),
         assemble_thumb("bl target", 0x8100003e, {"target": cave_va | 1})),
        # s_libs[NETCTL].flags (0x81002066): clear SYSMODULE_LIB_SHARED (0x11 -> 0x01)
        (0x81002066, bytes.fromhex("1100"), bytes.fromhex("0100")),
    ]
    check_no_reloc_overlap("sysmodule_net.elf", relocs, seg0_va, patches)
    patch_bytes_checked(buf, seg0_off, seg0_va, patches, "sysmodule_net.elf")
    append_seg0_cave(buf, cave_va, cave, "sysmodule_net.elf")

    kd_out = os.path.join(OUT_DIR, "kd")
    os.makedirs(kd_out, exist_ok=True)
    elf_out = os.path.join(OUT_DIR, "sysmodule_net.elf")
    skprx_out = os.path.join(kd_out, "sysmodule_net.skprx")
    open(elf_out, "wb").write(buf)
    pack_fself(elf_out, skprx_out, os.path.join(FW_DIR, "fs/os0/kd/bootimage.skprx"))

    print("  -- sysmodule_net cave --")
    print(disasm_thumb(cave, cave_va))
    print(f"  -> wrote {skprx_out} ({os.path.getsize(skprx_out)} bytes)")
    return skprx_out


def build_libnetctl():
    print("\n=== Patching vs0/sys/external/libnetctl.elf (offline SceLibNetCtl) ===")
    src = os.path.join(FW_DIR, "elf/vs0/sys/external/libnetctl.elf")
    buf = bytearray(open(src, "rb").read())
    _, _, phdrs = parse_elf_phdrs(buf)
    relocs = decode_sce_reloc_offsets(buf, phdrs)
    seg0_off, seg0_va = phdrs[0][1], phdrs[0][2]
    cave_va = 0x8100c3b0

    cave = assemble_cave_file(
        os.path.join(CAVES_DIR, "libnetctl_cave.S"),
        cave_va,
    )

    # Scan seg0 Thumb code for every BLX targeting the 5 SceShellSvc import stubs
    shellsvc_targets = {
        0x81009b28: (cave_va + 0x00, 74),  # SceShellSvc_B31E7F1C -> cave_get_svc
        0x81009b08: (cave_va + 0x04, 5),   # SceShellSvc_1FAB9A1E -> cave_ev_ok
        0x81009b18: (cave_va + 0x04, 8),   # SceShellSvc_7CBF442B -> cave_ev_ok
        0x81009b38: (cave_va + 0x04, 2),   # SceShellSvc_D943CE15 -> cave_ev_ok
        0x81009b48: (cave_va + 0x04, 6),   # SceShellSvc_FB03FBC9 -> cave_ev_ok
    }
    found = {k: 0 for k in shellsvc_targets}
    patches = []

    seg0_len = phdrs[0][4]
    off = 0
    while off + 4 <= seg0_len:
        hw1, hw2 = struct.unpack_from("<HH", buf, seg0_off + off)
        # Thumb-2 BLX (immediate): hw1 = 11110 S imm10, hw2 = 11 J1 0 J2 imm10H 0
        if (hw1 & 0xf800) == 0xf000 and (hw2 & 0xd001) == 0xc000:
            s = (hw1 >> 10) & 1
            j1 = (hw2 >> 13) & 1
            j2 = (hw2 >> 11) & 1
            i1 = (~(j1 ^ s)) & 1
            i2 = (~(j2 ^ s)) & 1
            imm24 = (s << 24) | (i1 << 23) | (i2 << 22) | ((hw1 & 0x3ff) << 12) | ((hw2 & 0x7fe) << 1)
            if s:
                imm24 -= 1 << 25
            va = seg0_va + off
            target = ((va + 4) & ~3) + imm24
            if target in shellsvc_targets:
                dst_va, _ = shellsvc_targets[target]
                orig = bytes(buf[seg0_off + off:seg0_off + off + 4])
                rep = assemble_thumb("bl target", va, {"target": dst_va | 1})
                patches.append((va, orig, rep))
                found[target] += 1
                off += 4
                continue
        off += 2

    for stub_va, (_, expected_count) in shellsvc_targets.items():
        assert found[stub_va] == expected_count, (
            f"libnetctl.elf: expected {expected_count} calls to {stub_va:#x}, found {found[stub_va]}"
        )

    check_no_reloc_overlap("libnetctl.elf", relocs, seg0_va, patches)
    patch_bytes_checked(buf, seg0_off, seg0_va, patches, "libnetctl.elf")
    append_seg0_cave(buf, cave_va, cave, "libnetctl.elf")

    # Relocate g_offline_svc (+0x08 -> +0x0c) and g_offline_vtable[5] (+0x20 -> (+0x24)|1)
    cave_off = cave_va - seg0_va
    append_sce_relocs_form0(
        buf,
        [
            (0, 2, 0, cave_off + 0x0c, cave_off + 0x08),
            (0, 2, 0, (cave_off + 0x24) | 1, cave_off + 0x20),
        ],
        "libnetctl.elf",
    )

    us_out = os.path.join(OUT_DIR, "us")
    os.makedirs(us_out, exist_ok=True)
    elf_out = os.path.join(OUT_DIR, "libnetctl.elf")
    suprx_out = os.path.join(us_out, "libnetctl.suprx")
    open(elf_out, "wb").write(buf)
    pack_fself(elf_out, suprx_out, os.path.join(FW_DIR, "fs/vs0/sys/external/libnetctl.suprx"))

    print("  -- libnetctl cave --")
    print(disasm_thumb(cave, cave_va))
    print(f"  -> wrote {suprx_out} ({os.path.getsize(suprx_out)} bytes, {len(patches)} call sites patched)")
    return suprx_out


# ==============================================================================
# 6e. os0:kd/modulemgr.elf -> modulemgr.skprx (boot_bundle overlay) +
#     vs0:sys/external/libshellsvc.elf -> us/libshellsvc.suprx
#
#     Without SceShell, ShellSvcClient::connect() fails with SERVER_NOT_FOUND
#     and ShellSvcClient::getClient() returns NULL even though m_pClient is a
#     valid disconnected IPMI::ClientImpl whose methods all safely check
#     m_sessionId == 0 and return IPMI_ERROR_NOT_CONNECTED. None of SceShellUtil,
#     SceShellSvc event wrappers, ScePromoterUtil, or SceNotificationUtil check
#     for NULL before dereferencing pClient->vtable (DFAR=0x0 DATA ABORT).
# ==============================================================================
def build_modulemgr():
    print("\n=== Patching modulemgr.elf (redirect preload libshellsvc.suprx -> ur0:gameos/us/) ===")
    src = os.path.join(FW_DIR, "elf/os0/kd/modulemgr.elf")
    buf = bytearray(open(src, "rb").read())
    _, _, phdrs = parse_elf_phdrs(buf)
    relocs = decode_sce_reloc_offsets(buf, phdrs)
    seg0_off, seg0_va = phdrs[0][1], phdrs[0][2]

    old_path = b"vs0:sys/external/libshellsvc.suprx\x00"
    new_path = b"ur0:gameos/us/libshellsvc.suprx\x00"
    new_path_padded = new_path + b"\x00" * (len(old_path) - len(new_path))

    patches = [
        # g_preloadModules[8].path (0x8100d4e4): vs0:sys/external/ -> ur0:gameos/us/
        (0x8100d4e4, old_path, new_path_padded),
        # g_preloadModules[8].flags (0x8100d0a4): clear PRELOAD_SHARED (0x32 -> 0x30)
        # matching apputil.suprx so each user process loads ur0:gameos/us/libshellsvc.suprx directly
        (0x8100d0a4, struct.pack("<I", 0x32), struct.pack("<I", 0x30)),
    ]
    check_no_reloc_overlap("modulemgr.elf", relocs, seg0_va, patches)
    patch_bytes_checked(buf, seg0_off, seg0_va, patches, "modulemgr.elf")

    elf_out = os.path.join(OUT_DIR, "modulemgr.elf")
    skprx_out = os.path.join(OUT_DIR, "modulemgr.skprx")
    open(elf_out, "wb").write(buf)
    pack_fself(elf_out, skprx_out, os.path.join(FW_DIR, "fs/os0/kd/modulemgr.skprx"))

    print(f"  -> wrote {skprx_out} ({os.path.getsize(skprx_out)} bytes)")
    return skprx_out


def build_libshellsvc():
    print("\n=== Patching vs0/sys/external/libshellsvc.elf (shell-less SceShellSvc) ===")
    src = os.path.join(FW_DIR, "elf/vs0/sys/external/libshellsvc.elf")
    buf = bytearray(open(src, "rb").read())
    _, _, phdrs = parse_elf_phdrs(buf)
    relocs = decode_sce_reloc_offsets(buf, phdrs)
    seg0_off, seg0_va = phdrs[0][1], phdrs[0][2]

    nop16 = bytes.fromhex("00bf")
    patches = [
        # 1. NOP all 7 (!m_connected -> return NULL) branches in ShellSvcClient::getClient()
        #    so callers receive the valid disconnected m_pClient instead of NULL:
        #      SceShellSvc_B31E7F1C (0x8100edbc): beq.n 0x8100ede0 -> nop
        (0x8100edd4, bytes.fromhex("04d0"), nop16),
        #      SceShellSvc_1FAB9A1E (0x8100ede2): beq.n 0x8100ee44 -> nop
        (0x8100ee38, bytes.fromhex("04d0"), nop16),
        #      SceShellSvc_D943CE15 (0x8100ee96): beq.n 0x8100ef1c -> nop
        (0x8100ef10, bytes.fromhex("04d0"), nop16),
        #      SceShellSvc_FB03FBC9 (0x8100efa0): beq.n 0x8100f01c -> nop
        (0x8100f010, bytes.fromhex("04d0"), nop16),
        #      SceShellSvc_BD4161B0 (0x8100f0c2): cbz r1, 0x8100f128 -> nop
        (0x8100f11c, bytes.fromhex("21b1"), nop16),
        #      SceShellSvc_8D4F9F2E (0x8100f164): cbz r1, 0x8100f1ca -> nop
        (0x8100f1be, bytes.fromhex("21b1"), nop16),
        #      SceShellSvc_B452A177 (0x8100f214): cbz r1, 0x8100f276 -> nop
        (0x8100f26a, bytes.fromhex("21b1"), nop16),
        # 2. ShellSvcClient::connect() (0x8100f2f8): short-circuit after !m_connected check
        #    at 0x8100f312 (zero relocs) to jump to epilogue (0x8100f398) returning
        #    SHELL_SVC_ERROR_SERVER_NOT_FOUND (0x80100961) without pipe open/printf spam
        (0x8100f312,
         bytes.fromhex("206801a9026800ab5568"),
         assemble_thumb(
             "movw r0, #0x0961; movt r0, #0x8010; b.n epilogue",
             0x8100f312,
             {"epilogue": 0x8100f398 | 1},
         )),
        # 3. SceShellUtil_D0DDEDBC (text clipboard length, 0x8100ea74): return 0 cleanly
        #    instead of trapping on __breakpoint(0) when SceTextClipboardSema is absent
        (0x8100ea74,
         bytes.fromhex("10b50020"),
         assemble_thumb("movs r0, #0; bx lr", 0x8100ea74)),
    ]
    check_no_reloc_overlap("libshellsvc.elf", relocs, seg0_va, patches)
    patch_bytes_checked(buf, seg0_off, seg0_va, patches, "libshellsvc.elf")

    us_out = os.path.join(OUT_DIR, "us")
    os.makedirs(us_out, exist_ok=True)
    elf_out = os.path.join(OUT_DIR, "libshellsvc.elf")
    suprx_out = os.path.join(us_out, "libshellsvc.suprx")
    open(elf_out, "wb").write(buf)
    pack_fself(elf_out, suprx_out, os.path.join(FW_DIR, "fs/vs0/sys/external/libshellsvc.suprx"))

    for va in (0x8100f312, 0x8100ea74):
        print(disasm_thumb(buf[seg0_off + va - seg0_va:seg0_off + va - seg0_va + 10], va))
    print(f"  -> wrote {suprx_out} ({os.path.getsize(suprx_out)} bytes)")
    return suprx_out


# ==============================================================================
# 6c. bootimage/av_config.elf -> kd/av_config.skprx
#     Allow kernel GameOS supervisor (without SceShell) to call:
#       - sceAVConfigSetDisplayBrightness (0xE0C1B743) -> native brightness control
#       - sceAVConfigDisplayOn (0x28AAF909) -> enables speaker/headphone routing
#       - sceAVConfigSetSystemVol (0xDC2EA264) -> hardware VOL+/VOL- control
#       - sceAVConfigMuteOn (0xA16F1898) -> VOL+ & VOL- mute
#       - sceAVConfigWriteRegSystemVol (0xC411D984) -> persist volume to regmgr
#     All 5 take only register args (no user pointers) and only check
#     sceSblACMgrIsSystemProgram(0) == 1 (blx 0x8100311c).
# ==============================================================================
def build_av_config():
    print("\n=== Patching bootimage/av_config.elf (GameOS audio, volume & brightness) ===")
    src = os.path.join(FW_DIR, "elf/os0/kd/bootimage/av_config.elf")
    buf = bytearray(open(src, "rb").read())
    _, _, phdrs = parse_elf_phdrs(buf)
    relocs = decode_sce_reloc_offsets(buf, phdrs)
    seg0_off, seg0_va = phdrs[0][1], phdrs[0][2]

    patches = [
        # sceAVConfigSetDisplayBrightness (0x81001985): blx 0x8100311c -> movs r0, #1; nop
        (0x81001994, bytes.fromhex("01f0c2eb"), assemble_thumb("movs r0, #1; nop", 0x81001994)),
        # sceAVConfigSetSystemVol (0x81001f61): blx 0x8100311c -> movs r0, #1; nop
        (0x81001f80, bytes.fromhex("01f0cce8"), assemble_thumb("movs r0, #1; nop", 0x81001f80)),
        # sceAVConfigWriteRegSystemVol (0x81002009): blx 0x8100311c -> movs r0, #1; nop
        (0x81002018, bytes.fromhex("01f080e8"), assemble_thumb("movs r0, #1; nop", 0x81002018)),
        # sceAVConfigMuteOn (0x8100211d): blx 0x8100311c -> movs r0, #1; nop
        (0x8100212a, bytes.fromhex("00f0f8ef"), assemble_thumb("movs r0, #1; nop", 0x8100212a)),
        # sceAVConfigDisplayOn (0x8100214d): blx 0x8100311c -> movs r0, #1; nop
        (0x8100215c, bytes.fromhex("00f0deef"), assemble_thumb("movs r0, #1; nop", 0x8100215c)),
    ]
    check_no_reloc_overlap("av_config.elf", relocs, seg0_va, patches)
    patch_bytes_checked(buf, seg0_off, seg0_va, patches, "av_config.elf")

    kd_out = os.path.join(OUT_DIR, "kd")
    os.makedirs(kd_out, exist_ok=True)
    elf_out = os.path.join(OUT_DIR, "av_config.elf")
    skprx_out = os.path.join(kd_out, "av_config.skprx")
    open(elf_out, "wb").write(buf)
    pack_fself(elf_out, skprx_out, os.path.join(FW_DIR, "fs/os0/kd/bootimage.skprx"))

    for va, _, _ in patches:
        print(disasm_thumb(buf[seg0_off + (va - seg0_va) - 2:seg0_off + (va - seg0_va) + 8], va - 2))
    print(f"  -> wrote {skprx_out} ({os.path.getsize(skprx_out)} bytes)")
    return skprx_out


# ==============================================================================
# 7. bootimage/appmgr.elf -> appmgr.skprx
# ==============================================================================
def build_appmgr():
    print("\n=== Patching bootimage/appmgr.elf ===")
    src = os.path.join(FW_DIR, "elf/os0/kd/bootimage/appmgr.elf")
    buf = bytearray(open(src, "rb").read())
    _, _, phdrs = parse_elf_phdrs(buf)
    relocs = decode_sce_reloc_offsets(buf, phdrs)
    seg0_off, seg0_va = phdrs[0][1], phdrs[0][2]

    # appmgrIsValidTitleId (0x8101828c..0x810182df, 84 bytes):
    # Accept any 9-char alphanumeric / '_' / '-' homebrew Title ID (e.g. VITASHELL)
    # followed by NUL, while preserving the NPXS1 system-title check at 0x810182e0.
    title_id_orig = bytes.fromhex(
        "38b5044603780d46"
        "413b192b33d8" "4378413b192b2fd8" "8378413b192b2bd8" "c378413b192b27d8"
        "0379303b092b23d8" "4379303b092b1fd8" "8379303b092b1bd8" "c379303b092b17d8"
        "037a303b092b13d8" "90f9093083b9"
    )
    assert len(title_id_orig) == 84
    title_id_patch = assemble_thumb(
        """
        push    {r3, r4, r5, lr}
        mov     r4, r0
        mov     r5, r1
        movs    r2, #0
    1:
        ldrb    r3, [r4, r2]
        subs    r3, #0x30
        cmp     r3, #9
        bls.n   2f
        subs    r3, #0x11
        cmp     r3, #25
        bls.n   2f
        subs    r3, #0x20
        cmp     r3, #25
        bls.n   2f
        ldrb    r3, [r4, r2]
        cmp     r3, #0x5f
        beq.n   2f
        cmp     r3, #0x2d
        bne.n   fail
    2:
        adds    r2, #1
        cmp     r2, #9
        bne.n   1b
        ldrb    r3, [r4, #9]
        cmp     r3, #0
        bne.n   fail
        b.n     pass
        """,
        0x8101828c,
        {"pass": 0x810182e0 | 1, "fail": 0x81018302 | 1},
    )
    assert len(title_id_patch) <= len(title_id_orig) and (len(title_id_patch) & 1) == 0
    title_id_patch += b"\x00\xbf" * ((len(title_id_orig) - len(title_id_patch)) // 2)

    patches = [
        # _appmgrProcessStartProcess error & success paths + appmgr_system suspend path:
        # SceSysrootForDriver_421EFC96 returns ENOTSUP (0x80010030) on CEX without deci4p_sdbgp,
        # triggering SCE_PANIC when launchOrigin==2 (sceAppMgrLaunchAppForDebugger).
        # Stub all 3 call sites to `movs r0, #0; nop`.
        (0x810012d8, bytes.fromhex("26f0f6ec"), assemble_thumb("movs r0, #0; nop", 0x810012d8)),
        (0x810013ce, bytes.fromhex("26f07cec"), assemble_thumb("movs r0, #0; nop", 0x810013ce)),
        (0x8100a2de, bytes.fromhex("1df0f4ec"), assemble_thumb("movs r0, #0; nop", 0x8100a2de)),
        # appmgrProcessCreateGame: beq.n 0x81001f04 -> b.n 0x81001f04 (skip sceKernelGrowBudget)
        (0x81001eee, bytes.fromhex("09d0"), assemble_thumb("b.n target", 0x81001eee, {"target": 0x81001f04 | 1})),
        # appmgrIsValidTitleId: accept any 9-char alphanumeric / '_' / '-' homebrew Title ID
        (0x8101828c, title_id_orig, title_id_patch),
        # appmgrMountProcessContent: allow non-PFS homebrew on ux0: (skip APPMGR_ERROR_NON_PFS_UX0)
        (0x8101f438, bytes.fromhex("00f02886"), assemble_thumb("nop; nop", 0x8101f438)),
        # appmgrMountProcessContent: skip FIOS2 drive-blacklist overlays so homebrew can access ux0:data/
        (0x8101f7bc, bytes.fromhex("f3d1"), assemble_thumb("b.n target", 0x8101f7bc, {"target": 0x8101f7a6 | 1})),
    ]
    check_no_reloc_overlap("appmgr.elf", relocs, seg0_va, patches)
    patch_bytes_checked(buf, seg0_off, seg0_va, patches, "appmgr.elf")

    elf_out = os.path.join(OUT_DIR, "appmgr.elf")
    skprx_out = os.path.join(OUT_DIR, "appmgr.skprx")
    open(elf_out, "wb").write(buf)
    pack_fself(elf_out, skprx_out, os.path.join(FW_DIR, "fs/os0/kd/bootimage.skprx"))

    for va, _, _ in patches[:3]:
        print(disasm_thumb(buf[seg0_off + (va - seg0_va):seg0_off + (va - seg0_va) + 12], va))
    print(disasm_thumb(buf[seg0_off + 0x1eea:seg0_off + 0x1f08], 0x81001eea))
    print(disasm_thumb(buf[seg0_off + 0x1f42c:seg0_off + 0x1f444], 0x8101f42c))
    print(f"  -> wrote {skprx_out} ({os.path.getsize(skprx_out)} bytes)")
    return skprx_out


# ==============================================================================
# 8. Build boot_bundle.bin (loaded to 0x51200000 by warm-reset trampoline)
# ==============================================================================
def build_bundle(out_path, files):
    assert len(files) <= GAMEOS_OVERLAY_MAX_FILES
    hooks = open(NSBL_HOOKS_BIN, "rb").read()
    assert len(hooks) <= HOOKS_PAD_SIZE, f"nsbl_hooks.bin too large: {len(hooks)}"

    # GameosOverlayTable header size: 8 + 12 * (48 + 8) = 680 -> align payload start to 0x40
    tbl_hdr_size = 8 + GAMEOS_OVERLAY_MAX_FILES * 56
    data_start = align_up(tbl_hdr_size, 0x40)

    payload = bytearray(data_start)
    entries = []
    for vpath, fpath in files:
        blob = open(fpath, "rb").read()
        off = align_up(len(payload), 0x40)
        if off > len(payload):
            payload += b"\x00" * (off - len(payload))
        payload += blob
        entries.append((vpath, off, len(blob)))

    struct.pack_into("<II", payload, 0, GAMEOS_OVERLAY_MAGIC, len(entries))
    for idx, (vpath, off, sz) in enumerate(entries):
        eb = vpath.encode("ascii")
        assert len(eb) < 48
        struct.pack_into("<48sII", payload, 8 + idx * 56, eb, off, sz)

    bundle = hooks + b"\x00" * (HOOKS_PAD_SIZE - len(hooks)) + bytes(payload)
    assert len(bundle) <= GAMEOS_MAX_BUNDLE_SIZE, (
        f"{out_path} exceeds GAMEOS_MAX_BUNDLE_SIZE ({len(bundle):#x} > {GAMEOS_MAX_BUNDLE_SIZE:#x})"
    )
    open(out_path, "wb").write(bundle)
    print(f"\n=== Built {os.path.basename(out_path)}: {len(bundle)} bytes ({len(bundle)/1024:.1f} KiB) ===")
    for vpath, off, sz in entries:
        print(f"  {vpath:28s}  @ table+{off:#07x}  ({sz:6d} bytes)")


def main():
    if not FW_DIR or not os.path.isdir(FW_DIR):
        sys.exit("FW_DIR is not set or does not exist (point FW_DIR to an extracted 3.65-CEX dump)")
    if not MKFSELF or not os.path.isfile(MKFSELF):
        sys.exit("MKFSELF is not set or does not exist (point MKFSELF to mkfself.py)")

    os.makedirs(OUT_DIR, exist_ok=True)
    if not os.path.exists(NSBL_HOOKS_BIN):
        sys.exit(f"Missing {NSBL_HOOKS_BIN} - build nsbl_hooks first")

    build_nsbl(24, "nsbl.bin")
    build_nsbl(26, "nsbl_net.bin")

    sysmem = build_sysmem()
    acmgr = build_acmgr()
    authmgr = build_authmgr()
    sdif = build_sdif()
    sdstor = build_sdstor()
    modulemgr = build_modulemgr()

    sysstatemgr = build_sysstatemgr("ur0:gameos/psp2config.txt", "sysstatemgr")
    sysstatemgr_net = build_sysstatemgr("ur0:gameos/psp2cfg_n.txt", "sysstatemgr_net")

    processmgr = build_processmgr(24, 1, "processmgr")
    processmgr_venezia = build_processmgr(24, 26, "processmgr_venezia")
    processmgr_net = build_processmgr(26, 1, "processmgr_net")
    processmgr_venezia_net = build_processmgr(26, 26, "processmgr_venezia_net")

    build_appmgr()
    extract_bootimage_kd()
    build_av_config()
    build_power()
    build_net_ps()
    build_sysmodule_net()
    build_libnetctl()
    build_libshellsvc()

    common_bundle = [
        ("os0:kd/sysmem.skprx",    sysmem),
        ("os0:kd/acmgr.skprx",     acmgr),
        ("os0:kd/sdif.skprx",      sdif),
        ("os0:kd/sdstor.skprx",    sdstor),
        ("os0:kd/authmgr.skprx",   authmgr),
        ("os0:kd/modulemgr.skprx", modulemgr),
    ]

    build_bundle(
        os.path.join(OUT_DIR, "boot_bundle.bin"),
        common_bundle + [
            ("os0:kd/sysstatemgr.skprx", sysstatemgr),
            ("os0:kd/processmgr.skprx",  processmgr),
        ],
    )
    build_bundle(
        os.path.join(OUT_DIR, "boot_bundle_venezia.bin"),
        common_bundle + [
            ("os0:kd/sysstatemgr.skprx", sysstatemgr),
            ("os0:kd/processmgr.skprx",  processmgr_venezia),
        ],
    )
    build_bundle(
        os.path.join(OUT_DIR, "boot_bundle_net.bin"),
        common_bundle + [
            ("os0:kd/sysstatemgr.skprx", sysstatemgr_net),
            ("os0:kd/processmgr.skprx",  processmgr_net),
        ],
    )
    build_bundle(
        os.path.join(OUT_DIR, "boot_bundle_venezia_net.bin"),
        common_bundle + [
            ("os0:kd/sysstatemgr.skprx", sysstatemgr_net),
            ("os0:kd/processmgr.skprx",  processmgr_venezia_net),
        ],
    )
    print("\nALL 3.65-CEX BINARY PATCHES VERIFIED AND PACKED SUCCESSFULLY!")


if __name__ == "__main__":
    main()
