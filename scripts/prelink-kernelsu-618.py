#!/usr/bin/env python3
"""Rewrite BakaSU kernelsu.ko undefined symbols to absolute vmlinux addresses.

The module is loaded by first-stage init from vendor_ramdisk modules.load, not
by ksuinit (init_boot is off-limits).  Standard module loading resolves only
EXPORT_SYMBOL entries, while BakaSU needs ~250 unexported kernel symbols.
With nokaslr, link-time vmlinux addresses are the runtime addresses, so
prelinking every SHN_UNDEF symbol to SHN_ABS removes the need for ksymtab
lookups and for init_boot's relocation-aware ksuinit.
"""
import argparse
import struct
import subprocess
import sys


def parse_elf64_le(path):
    data = bytearray(open(path, "rb").read())
    if data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        sys.exit("need ELF64 little-endian: " + path)
    e_shoff = struct.unpack_from("<Q", data, 0x28)[0]
    e_shentsize = struct.unpack_from("<H", data, 0x3A)[0]
    e_shnum = struct.unpack_from("<H", data, 0x3C)[0]
    e_shstrndx = struct.unpack_from("<H", data, 0x3E)[0]
    shs = []
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        sh = struct.unpack_from("<IIQQQQIIQQ", data, off)
        shs.append({
            "name": sh[0], "type": sh[1], "flags": sh[2], "addr": sh[3],
            "offset": sh[4], "size": sh[5], "link": sh[6], "info": sh[7],
            "addralign": sh[8], "entsize": sh[9],
        })
    shstr = shs[e_shstrndx]
    names = data[shstr["offset"]:shstr["offset"] + shstr["size"]]
    for sh in shs:
        end = names.index(b"\0", sh["name"])
        sh["sname"] = names[sh["name"]:end].decode()
    return data, shs


def load_vmlinux_symbols(vmlinux):
    out = subprocess.check_output(["nm", "--defined-only", vmlinux], text=True)
    syms = {}
    for line in out.splitlines():
        parts = line.split()
        if len(parts) >= 3:
            try:
                addr = int(parts[0], 16)
            except ValueError:
                continue
            syms.setdefault(parts[2], addr)
    return syms


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("module")
    ap.add_argument("vmlinux")
    ap.add_argument("-o", "--output", required=True)
    args = ap.parse_args()

    data, shs = parse_elf64_le(args.module)
    symtab = next(sh for sh in shs if sh["sname"] == ".symtab")
    strtab_sh = shs[symtab["link"]]
    strtab = data[strtab_sh["offset"]:strtab_sh["offset"] + strtab_sh["size"]]
    syms = load_vmlinux_symbols(args.vmlinux)
    entsize = symtab["entsize"] or 24
    count = symtab["size"] // entsize
    patched = 0
    missing = []
    for i in range(count):
        off = symtab["offset"] + i * entsize
        st_name, _st_info, _st_other, st_shndx, _st_value, _st_size = \
            struct.unpack_from("<IBBHQQ", data, off)
        if st_shndx != 0 or st_name == 0:
            continue
        end = strtab.index(b"\0", st_name)
        name = strtab[st_name:end].decode()
        addr = syms.get(name)
        if addr is None:
            missing.append(name)
            continue
        struct.pack_into("<H", data, off + 6, 0xFFF1)   # SHN_ABS
        struct.pack_into("<Q", data, off + 8, addr)
        patched += 1
    if missing:
        sys.exit("missing %d symbols in vmlinux: %s" %
                 (len(missing), ", ".join(missing[:30])))
    open(args.output, "wb").write(data)
    print("prelinked %d undefined symbols -> %s" % (patched, args.output))


if __name__ == "__main__":
    main()
