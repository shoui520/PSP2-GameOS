#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 shoui520
"""
check_nids_365.py - 3.65-CEX kernel NID verifier.

Parses SceModuleExports from extracted 3.65-CEX ELFs in $FW_DIR/elf/os0/kd/
and checks every imported (libnid, nid) of the supplied .velf / .elf files.
"""

import glob
import os
import struct
import sys

FW_DIR = os.environ.get("FW_DIR", "")
FW_VER = os.environ.get("FW_VER", "3.65")


def find_fw_kd_sources(fw_dir):
    """Support both agent/fw (elf/os0/kd/**/*.elf) and sceutils (fs_dec/os0/kd/*.elf + bootimage/*.skprx)."""
    sources = []
    elf_kd = os.path.join(fw_dir, "elf", "os0", "kd")
    if os.path.isdir(elf_kd):
        sources.extend(sorted(glob.glob(os.path.join(elf_kd, "**/*.elf"), recursive=True)))
    else:
        fs_dec_kd = os.path.join(fw_dir, "fs_dec", "os0", "kd")
        if os.path.isdir(fs_dec_kd):
            sources.extend(sorted(glob.glob(os.path.join(fs_dec_kd, "*.elf"))))
        bootimg = os.path.join(fw_dir, "bootimage")
        if os.path.isdir(bootimg):
            sources.extend(sorted(glob.glob(os.path.join(bootimg, "*.skprx"))))
            sources.extend(sorted(glob.glob(os.path.join(bootimg, "*.elf"))))
    return [p for p in sources if not os.path.basename(p).startswith("bootimage")]


def parse_elf(path):
    data = open(path, "rb").read()
    assert data[:4] == b"\x7fELF", f"{path}: not an ELF"
    e_entry, e_phoff = struct.unpack_from("<II", data, 0x18)
    e_phentsize, e_phnum = struct.unpack_from("<HH", data, 0x2a)
    phdrs = [
        struct.unpack_from("<8I", data, e_phoff + i * e_phentsize)
        for i in range(e_phnum)
    ]
    loads = [p for p in phdrs if p[0] == 1]

    def va_to_off(va):
        for p in loads:
            if p[2] <= va < p[2] + p[4]:
                return p[1] + (va - p[2])
        return None

    def read_cstr(va):
        off = va_to_off(va)
        if off is None:
            return f"<0x{va:08x}>"
        end = data.index(b"\x00", off)
        return data[off:end].decode("ascii", errors="replace")

    # SceModuleInfo is located via e_entry (seg << 30 | offset) in seg0
    seg_idx = e_entry >> 30
    mod_off = e_entry & 0x3fffffff
    seg0 = loads[seg_idx]
    mi_off = seg0[1] + mod_off
    mi_name = data[mi_off + 4:mi_off + 31].split(b"\x00", 1)[0].decode("ascii", errors="replace")
    libent_top, libent_btm, libstub_top, libstub_btm = struct.unpack_from("<4I", data, mi_off + 0x24)

    def resolve_seg_ref(ref):
        # In Sony ELFs libent/libstub are segment-relative offsets into seg0 (bits 31:30 = seg)
        # In VitaSDK velfs they are also offsets into seg0.
        s = ref >> 30
        o = ref & 0x3fffffff
        if s < len(loads) and o <= loads[s][4]:
            return loads[s][1] + o
        off = va_to_off(ref)
        assert off is not None, f"{path}: cannot resolve ref {ref:#x}"
        return off

    # Exports
    exports = []
    pos = resolve_seg_ref(libent_top)
    end = resolve_seg_ref(libent_btm)
    while pos < end:
        sz = data[pos]
        if sz == 0:
            break
        nfunc, nvar, ntls = struct.unpack_from("<HHH", data, pos + 6)
        libnid, libname_va, nid_tbl_va, ent_tbl_va = struct.unpack_from("<4I", data, pos + 16)
        libname = read_cstr(libname_va) if libname_va else "<anon>"
        nid_off = va_to_off(nid_tbl_va)
        fnids = list(struct.unpack_from(f"<{nfunc}I", data, nid_off)) if (nfunc and nid_off is not None) else []
        vnids = list(struct.unpack_from(f"<{nvar}I", data, nid_off + nfunc * 4)) if (nvar and nid_off is not None) else []
        exports.append((libnid, libname, fnids, vnids))
        pos += sz

    # Imports
    imports = []
    pos = resolve_seg_ref(libstub_top)
    end = resolve_seg_ref(libstub_btm)
    while pos < end:
        sz = data[pos]
        if sz == 0:
            break
        nfunc, nvar, ntls = struct.unpack_from("<HHH", data, pos + 6)
        if sz == 0x24:
            libnid, libname_va, fnid_va, _, vnid_va, _ = struct.unpack_from("<6I", data, pos + 12)
        elif sz == 0x34:
            libnid, libname_va, _, fnid_va, _, vnid_va, _ = struct.unpack_from("<7I", data, pos + 16)
        else:
            raise ValueError(f"{path}: unexpected SceModuleImports size {sz:#x}")
        libname = read_cstr(libname_va) if libname_va else "<anon>"
        fnids = list(struct.unpack_from(f"<{nfunc}I", data, va_to_off(fnid_va))) if (nfunc and fnid_va) else []
        vnids = list(struct.unpack_from(f"<{nvar}I", data, va_to_off(vnid_va))) if (nvar and vnid_va) else []
        imports.append((libnid, libname, fnids, vnids))
        pos += sz

    return mi_name, exports, imports


def load_fw_db(fw_dir, extra_elfs=()):
    func_db = {}  # (libnid, funcnid) -> (elf_basename, libname)
    var_db = {}
    lib_names = {}
    sources = find_fw_kd_sources(fw_dir)
    for p in sources + list(extra_elfs):
        try:
            _, exps, _ = parse_elf(p)
        except Exception:
            continue
        rel = os.path.relpath(p, fw_dir) if p.startswith(fw_dir) else os.path.basename(p)
        for libnid, libname, fnids, vnids in exps:
            lib_names[libnid] = (rel, libname)
            for nid in fnids:
                func_db[(libnid, nid)] = (rel, libname)
            for nid in vnids:
                var_db[(libnid, nid)] = (rel, libname)
    return func_db, var_db, lib_names


def main():
    if not FW_DIR or not os.path.isdir(FW_DIR):
        sys.exit("FW_DIR is not set or does not exist (set FW_DIR to an extracted CEX dump)")

    if len(sys.argv) < 2:
        print("Usage: check_nids_365.py [--allow-taihen] [--extra-elf <file.velf>] <file.velf> ...")
        sys.exit(0)

    allow_taihen = False
    extra_elfs = []
    paths = []
    i = 1
    while i < len(sys.argv):
        a = sys.argv[i]
        if a == "--allow-taihen":
            allow_taihen = True
        elif a == "--extra-elf" and i + 1 < len(sys.argv):
            i += 1
            extra_elfs.append(sys.argv[i])
        else:
            paths.append(a)
        i += 1

    func_db, var_db, lib_names = load_fw_db(FW_DIR, extra_elfs)
    if not func_db:
        sys.exit(f"No kernel ELFs found in {FW_DIR}")
    print(f"Loaded {len(func_db)} exported functions and {len(var_db)} vars from {FW_VER}-CEX os0:kd ELFs.")

    errors = 0
    for path in paths:
        mod_name, _, imps = parse_elf(path)
        print(f"\n=== Auditing {path} ({mod_name}) ===")
        for libnid, libname, fnids, vnids in imps:
            if allow_taihen and libname == "taihenForKernel":
                print(f"  [OK-taihen] {libname} ({libnid:#010x}): {len(fnids)} funcs")
                continue
            for nid in fnids:
                hit = func_db.get((libnid, nid))
                if hit is None:
                    print(f"  [MISSING FUNC] {libname} ({libnid:#010x}) NID {nid:#010x} NOT IN {FW_VER}-CEX!")
                    errors += 1
                else:
                    print(f"  [OK] {libname:28s} ({libnid:#010x}) : {nid:#010x} -> {hit[0]}")
            for nid in vnids:
                hit = var_db.get((libnid, nid))
                if hit is None:
                    print(f"  [MISSING VAR ] {libname} ({libnid:#010x}) NID {nid:#010x} NOT IN {FW_VER}-CEX!")
                    errors += 1
                else:
                    print(f"  [OK] {libname:28s} ({libnid:#010x}) : VAR {nid:#010x} -> {hit[0]}")

    if errors:
        print(f"\nFAILED: {errors} missing {FW_VER}-CEX NID(s)!")
        sys.exit(1)
    print(f"\nALL IMPORTED NIDS VERIFIED PRESENT IN {FW_VER}-CEX!")


if __name__ == "__main__":
    main()
