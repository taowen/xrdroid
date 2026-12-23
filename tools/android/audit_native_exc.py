#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Read-only nativeExc inventory for the Sanbuff 1.6 ARM64 reference and a local APK.

Requires pyelftools. Add androguard for --calls. The optional --exports root is
a sanbuff-cpp checkout containing the existing DecompileAll.java INDEX.tsv files.
No APK, binary, or decompiled source is written to the checkout.
"""
import argparse
from collections import deque
import hashlib
import io
from pathlib import Path
import struct
from zipfile import ZipFile

from elftools.elf.elffile import ELFFile


REFERENCE_SHA256 = "3afd0e18ecb7cfd7ccc97eb090ca274758eefd058a7284095ae7ae4c70e0d66d"
SYMBOL = "Java_com_sanbuff_virtual_VApp_nativeExc"
# ELF virtual addresses: relative jump table, branch base, default case.
TABLES = {
    "libnative": (0x19200, 0x7D124, 0x7E0A0),
    "libvhost": (0xD060, 0x2E8B0, 0x2F274),
}


def export_delta(root, name, data, entry):
    library = root / "app/src/main/jniLibs/arm64-v8a" / (name + ".so")
    if data != library.read_bytes():
        raise ValueError(f"{library} differs from reference APK")
    index = root / "native/decompiled" / name / "INDEX.tsv"
    for row in index.read_text(encoding="utf-8").splitlines():
        address, symbol, _, status = row.split("\t")
        if symbol == SYMBOL and status == "ok":
            return int(address, 16) - entry
    raise ValueError(f"missing {SYMBOL} in {index}")


def inspect_library(archive, name, exports):
    data = archive.read(f"lib/arm64-v8a/{name}.so")
    elf = ELFFile(io.BytesIO(data))
    entry = elf.get_section_by_name(".dynsym").get_symbol_by_name(SYMBOL)[0]["st_value"]
    table, base, default = TABLES[name]
    offsets = struct.unpack_from("<23i", data, next(elf.address_offsets(table)))
    print(f"{name} nativeExc ELF {entry:#x}")
    delta = export_delta(exports, name, data, entry) if exports else None
    for op, offset in enumerate(offsets, 1):
        pc = base + offset
        if pc == default:
            continue
        location = f"  Ghidra {pc + delta:#x}" if delta is not None else ""
        print(f"  {op:2}  ELF {pc:#x}{location}")


def show_calls(path):
    from loguru import logger
    logger.disable("androguard")
    from androguard.core.dex import DEX

    # Show the actual invoke and preceding instructions. Nearby constants
    # alone do not establish the argument value across control-flow joins.
    with ZipFile(path) as archive:
        for name in archive.namelist():
            if not (name.startswith("classes") and name.endswith(".dex")):
                continue
            for cls in DEX(archive.read(name)).get_classes():
                for method in cls.get_methods():
                    previous = deque(maxlen=5)
                    for ins in method.get_instructions():
                        text = ins.get_name() + " " + ins.get_output()
                        if text.startswith("invoke") and "VApp;->nativeExc(" in text:
                            print(path.name, name, cls.get_name(), method.get_name())
                            print(*previous, text, sep="\n    ")
                        previous.append(text)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path)
    parser.add_argument("--exports", type=Path, help="sanbuff-cpp checkout")
    parser.add_argument("--calls", action="store_true", help="print DEX call sites")
    parser.add_argument("--candidate", type=Path, help="also print this APK's DEX calls")
    args = parser.parse_args()
    if hashlib.sha256(args.reference.read_bytes()).hexdigest() != REFERENCE_SHA256:
        parser.error("reference SHA-256 mismatch, cannot use version-specific jump tables")
    with ZipFile(args.reference) as archive:
        for name in TABLES:
            inspect_library(archive, name, args.exports)
    if args.calls or args.candidate:
        show_calls(args.reference)
    if args.candidate:
        show_calls(args.candidate)


if __name__ == "__main__":
    main()
