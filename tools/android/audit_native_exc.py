#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Read-only nativeExc inventory for the Sanbuff 1.6 ARM64 reference and a local APK.

Requires pyelftools. Add androguard for --calls. The optional --exports root is
a sanbuff-cpp checkout containing the existing DecompileAll.java INDEX.tsv files.
No APK, binary, or decompiled source is written to the checkout.
"""
import argparse
from collections import Counter, deque
import csv
import hashlib
import io
from pathlib import Path
import re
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


def export_delta(root, name, data, symbol):
    entry = symbol["st_value"]
    symbols = root / "native/symbols" / (name + ".exports.tsv")
    if symbols.exists():
        with symbols.open(encoding="utf-8", newline="") as source:
            matches = [row for row in csv.DictReader(source, delimiter="\t") if row["name"] == SYMBOL]
        if len(matches) != 1 or int(matches[0]["address"], 16) != entry or (
                int(matches[0]["size"]) != symbol["st_size"] or matches[0]["type"] != "FUNC"):
            raise ValueError(f"{symbols} disagrees with the reference nativeExc symbol")
        print(f"  export-symbols.tsv matches ELF {entry:#x}, size {symbol['st_size']}")
    library = root / "app/src/main/jniLibs/arm64-v8a" / (name + ".so")
    if data != library.read_bytes():
        raise ValueError(f"{library} differs from reference APK")
    index = root / "native/decompiled" / name / "INDEX.tsv"
    for row in index.read_text(encoding="utf-8").splitlines():
        address, symbol, _, status = row.split("\t")
        if symbol == SYMBOL and status == "ok":
            return int(address, 16) - entry
    raise ValueError(f"missing {SYMBOL} in {index}")


def inspect_interface_tables(elf, data, sizes):
    """Resolve the reference interface registry independently of nativeExc."""
    def at(address):
        return next(elf.address_offsets(address))

    def string(address):
        pos = at(address)
        return data[pos:data.index(b"\0", pos)].decode("ascii")

    # The descriptor lookup loads rows at stride 16 and calls the second
    # pointer. The selected registrar passes a 12-row table to 0x1bd3bc.
    for pc, expected in ((0x1BD8D0, "c8954710 0811098b"),
                         (0x1BD8DC, "00013fd6"),
                         (0x1C5438, "00c04310 81018052"),
                         (0x1C99E4, "20a94110 41008052")):  # ADR 0x24cf08, two rows
        raw = bytes.fromhex(expected)
        if not data.startswith(raw, at(pc)):
            raise ValueError(f"unexpected interface lookup at {pc:#x}")
    reloc = {row["r_offset"]: row["r_addend"]
             for row in elf.get_section_by_name(".rela.dyn").iter_relocations()
             if row["r_info_type"] == 1027}  # R_AARCH64_RELATIVE
    aliases = tuple(string(reloc[reloc[0x24C730] + i * 8]) for i in range(3))
    if (string(reloc[0x24C728]) != "svc.bind"
            or aliases != ("bindService", "bindIsolatedService", "bindServiceInstance")
            or string(reloc[0x24C738]) != "(Landroid/app/IApplicationThread;"
            or reloc[0x24C748] != 0x1C1A78):
        raise ValueError("review svc.bind callback and aliases")
    print("svc.bind -> 0x1c1a78", *aliases)
    if string(reloc[0x2550C0]) != "android.content.IContentService":
        raise ValueError("unexpected content service descriptor")
    # NC1 AppOps registration copies 0x50 bytes and visits five name / handler
    # pairs. Do not infer device-specific methods from the descriptor alone.
    for pc, words in ((0x1428D0, "410800d0 21000591 020a80d2"),
                      (0x1428EC, "081500f1"),
                      (0x142930, "880800f0 007140f9"),
                      (0x142958, "890800f0 207540f9")):
        if not data.startswith(bytes.fromhex(words), at(pc)):
            raise ValueError(f"unexpected AppOps registration at {pc:#x}")
    if (string(reloc[0x2550E0]) != "android.app.IAppOpsService" or
            string(reloc[0x2550E8]) != "com.android.internal.app.IAppOpsService"):
        raise ValueError("unexpected AppOps descriptors")
    for i, name in enumerate(("checkOperation", "noteOperation", "startOperation",
                              "finishOperation", "checkPackage")):
        row = 0x24C140 + i * 16
        handler = reloc[row + 8]
        if (string(reloc[row]) != "TRANSACTION_" + name or
                handler != (0x142BB8 if name == "checkPackage" else 0x142994)):
            raise ValueError(f"unexpected AppOps row at {row:#x}")
        print(f"  AppOps {name} handler {handler:#x}")
    interfaces = {}
    for row in range(0x24CB88, 0x24CC38, 16):
        descriptor, registrar = string(reloc[row]), reloc[row + 8]
        if descriptor in interfaces or registrar not in sizes:
            raise ValueError(f"invalid registrar for {descriptor}")
        interfaces[descriptor] = registrar
        print(f"  interface {descriptor} registrar {registrar:#x}")
    # The interface-specific registrar is separate from the 0x146e94
    # callbacks. The 10 and 5 rows are adjacent in the packaged ELF.
    pm = "android.content.pm.IPackageManager"
    if interfaces.get(pm) != 0x1CFCA8:
        raise ValueError("unexpected IPackageManager registrar")
    # 0x13caf8 excludes descriptors owned exclusively by the endpoint
    # table. package has byte +0x31 set, so it skips that exclusion.
    if (reloc[0x256180] != 0x1704450 or string(reloc[0x256188]) != "package"
            or data[at(0x2561B0):at(0x2561B0) + 3] != bytes((1, 1, 0))
            or not data.startswith(bytes.fromhex("08c54039 68000036 01000014 25000014"), at(0x1DE8CC))):
        raise ValueError("unexpected package endpoint registration flags")
    if reloc[0x24DAD8] != 0x1DDB48 or reloc[0x24DAE0] != 0x1DDBC4:
        raise ValueError("unexpected package endpoint vtable")
    for pc, code in ((0x1CFCB8, "c09d3e10 41018052"), (0x1CFCCC, "a0ae3e10 a1008052")):
        if not data.startswith(bytes.fromhex(code), at(pc)):
            raise ValueError(f"unexpected package table selection at {pc:#x}")
    package_rows = (
        ("notifyDexLoad", 0x1CD9E0), ("getApplicationInfo", 0x1CBD40),
        ("getPackageInfo", 0x1CC6AC), ("getActivityInfo", 0x1CC9EC),
        ("getServiceInfo", 0x1CCDA0), ("getProviderInfo", 0x1CD240),
        ("getInstallerPackageName", 0x1CD284), ("getPackageUid", 0x1CD478),
        ("getPackagesForUid", 0x1CD664), ("getNameForUid", 0x1CD8A8),
        ("resolveContentProvider", 0x1CE154), ("resolveIntent", 0x1CE554),
        ("resolveService", 0x1CEF00), ("queryIntentServices", 0x1CF3F0),
        ("queryIntentReceivers", 0x1CFC64),
    )
    for i, (operation, handler) in enumerate(package_rows):
        row = 0x24D070 + i * 0x38
        if (string(reloc[row]) != pm or string(reloc[row + 8]) != "android/content/pm/IPackageManager$Stub"
                or string(reloc[row + 16]) != "TRANSACTION_" + operation or reloc[row + 32] != handler):
            raise ValueError(f"unexpected package manager row at {row:#x}")
        print(f"  IPackageManager {operation} handler {handler:#x}")
    task = "android.app.IActivityTaskManager"
    if interfaces[task] != 0x1C9920:
        raise ValueError("unexpected IActivityTaskManager registrar")
    for row, operation, handler in ((0x24CF08, "startActivity", 0x1C6204),
                                    (0x24CF40, "getActivityOptions", 0x1C6080)):
        if (string(reloc[row]) != task or string(reloc[row + 8]) != "android/app/IActivityTaskManager$Stub"
                or string(reloc[row + 16]) != "TRANSACTION_" + operation or reloc[row + 32] != handler):
            raise ValueError(f"unexpected task manager row at {row:#x}")
        print(f"  ActivityTaskManager {operation} handler {handler:#x}")
    manager = "android.app.IActivityManager"
    if interfaces[manager] != 0x1C5428:
        raise ValueError("unexpected IActivityManager registrar")
    expected = (
        "unregisterReceiver", "registerReceiver", "registerReceiverWithFeature",
        "startService", "stopService", "stopServiceToken", "unbindService",
        "serviceDoneExecuting", "setServiceForeground", "publishService",
        "finishReceiver", "publishContentProviders",
    )
    verified = {"unregisterReceiver": 0x1BDDE4, "finishReceiver": 0x1C4124,
                "registerReceiver": 0x1BECF0, "registerReceiverWithFeature": 0x1BECF0,
                "setServiceForeground": 0x1C468C, "publishContentProviders": 0x1C3C80}
    for i, name in enumerate(expected):
        row = 0x24CC38 + 0x38 * i
        handler = reloc[row + 32]
        if (string(reloc[row]) != manager or handler not in sizes or
                string(reloc[row + 16]) != "TRANSACTION_" + name):
            raise ValueError(f"unexpected ActivityManager row {i}")
        if name in verified and handler != verified[name]:
            raise ValueError(f"unexpected {name} handler")
        print(f"  ActivityManager[{i}] {name} handler {handler:#x}")


def direct_calls(elf, data, start, length):
    offset = next(elf.address_offsets(start))
    for pos in range(0, length - 3, 4):
        insn, = struct.unpack_from("<I", data, offset + pos)
        if insn >> 26 != 0b100101:  # AArch64 BL, signed imm26 in words
            continue
        displacement = ((insn & 0x3ffffff) ^ 0x2000000) - 0x2000000
        yield start + pos + displacement * 4


def verify_calls(elf, data, start, length, expected):
    found = [addr for addr in direct_calls(elf, data, start, length) if addr in expected]
    if found != expected:
        raise ValueError(f"reference calls at {start:#x} differ: {found}")
    print(f"  ELF {start:#x} calls " + ", ".join(hex(addr) for addr in found))


def check_bootstrap(archive, directory, library):
    """Inspect direct call sites in the packaged ARM64 code using matching local symbols."""
    data = archive.read("lib/arm64-v8a/" + library)
    elf = ELFFile(io.BytesIO(data))
    local = ELFFile(io.BytesIO((directory / library).read_bytes()))

    def build_id(image):
        return next(image.get_section_by_name(".note.gnu.build-id").iter_notes())["n_desc"]

    if build_id(elf) != build_id(local):
        raise ValueError(f"{library} symbol file build ID mismatch")
    common = ["init_host_features", "enter_host_attach"]
    worker = ["init_seccomp_arm_with_diag", "init_runtime", "stub_registry_ready",
              "acquire_generation_lock", "stub_registry_ready", *common,
              "release_generation_lock"]
    helpers = {}
    for symbol in local.get_section_by_name(".symtab").iter_symbols():
        name = symbol.name
        if "ensure_engine_initialized" in name:
            raise ValueError(f"{library} still contains lazy engine initialization")
        if name.startswith("_ZN4desk") and symbol["st_value"]:
            for key in set(worker):
                if name.startswith(f"_ZN4desk{len(key)}{key}E"):
                    helpers[symbol["st_value"]] = key

    def calls(entry):
        sym = elf.get_section_by_name(".dynsym").get_symbol_by_name(entry)[0]
        return [helpers[addr] for addr in direct_calls(elf, data, sym["st_value"], sym["st_size"])
                if addr in helpers]

    sites = calls("JNI_OnLoad")
    expected = worker if library == "libnative.so" else ["init_runtime", *common]
    # Clang may emit a separate lock release on the exceptional exit.
    if sites != expected and not (expected == worker and sites == worker + ["release_generation_lock"]):
        raise ValueError(f"{library} unexpected bootstrap sites {sites}")
    if calls(SYMBOL):
        raise ValueError(f"{library} nativeExc directly calls bootstrap helpers")
    print(f"  {library} {build_id(elf)} JNI_OnLoad sites {sites}, nativeExc bootstrap sites []")


def verify_callback(elf, data, pc, reg, handler):
    insn, = struct.unpack_from("<I", data, next(elf.address_offsets(pc)))
    imm = (insn >> 5 & 0x7FFFF) << 2 | (insn >> 29 & 3)
    if insn & 0x9F00001F != 0x10000000 | reg or pc + (imm ^ 0x100000) - 0x100000 != handler:
        raise ValueError(f"unexpected callback at {pc:#x}")
    print(f"  ELF {pc:#x} selects callback {handler:#x} in x{reg}")


def verify_string_load(elf, data, pc, reg, value):
    page, add = struct.unpack_from("<II", data, next(elf.address_offsets(pc)))
    if (page & 0x9F00001F != 0x90000000 | reg or
            add & 0xFFC003FF != 0x91000000 | reg << 5 | reg):
        raise ValueError(f"unexpected Framework string load at {pc:#x}")
    imm = ((page >> 5 & 0x7FFFF) << 2) | (page >> 29 & 3)
    address = (pc & ~4095) + (((imm ^ 0x100000) - 0x100000) << 12) + (add >> 10 & 4095)
    pos = next(elf.address_offsets(address))
    if not data.startswith(value + b"\0", pos):
        raise ValueError(f"unexpected Framework string at {address:#x}")
    print(f"  ELF {pc:#x} loads {value.decode()}")


def inspect_package_queries(elf, data, sizes, imports):
    """Check both ARM64 package registration paths and their request and reply handlers."""
    def verify(start, length, expected):
        verify_calls(elf, data, start, length, expected)

    package_queries = (
        (0x146EB0, b"getComponentEnabledSetting", 0x1474DC),
        (0x146EF4, b"setComponentEnabledSetting", 0x147578),
        (0x146F38, b"notifyDexLoad", 0x14763C),
        (0x146F7C, b"getActivityInfo", 0x147670),
        (0x146FC0, b"getPackageInfo", 0x1479A0),
        (0x147004, b"checkUidPermission", 0x147C14),
        (0x147048, b"checkPermission", 0x147C9C),
        (0x14708C, b"checkSignatures", 0x147D44),
        (0x1470D0, b"getApplicationInfo", 0x147DC8),
        (0x147114, b"getServiceInfo", 0x147FE0),
        (0x147158, b"getProviderInfo", 0x148020),
        (0x14719C, b"resolveContentProvider", 0x148060),
        (0x1471E0, b"getInstallerPackageName", 0x1483F0),
        (0x147224, b"getPackagesForUid", 0x1484A0),
        (0x1472D8, b"getNameForUid", 0x148648),
        (0x14731C, b"isInstantApp", 0x148730),
        (0x147360, b"queryIntentServices", 0x1487C0),
        (0x1473A4, b"queryIntentReceivers", 0x148EE8),
        (0x1473E8, b"resolveIntent", 0x149610),
        (0x14742C, b"resolveService", 0x149CE8),
    )
    # Each registration resolves the transaction field in x1, then loads
    # its callback in x2 at +0x34 before calling the registrar.
    for pc, name, handler in package_queries:
        verify_string_load(elf, data, pc, 1, b"TRANSACTION_" + name)
        verify_callback(elf, data, pc + 0x34, 2, handler)
        verify(pc + 8, 0x34, [0x14C30C, 0x13CAF8])
    # Two exceptional layouts. The UID aliases share one callback and
    # the final registration belongs to the separate installer interface.
    verify_string_load(elf, data, 0x147268, 1, b"TRANSACTION_getPackageUid")
    verify_string_load(elf, data, 0x147290, 1, b"TRANSACTION_getPackageUidAsUser")
    verify_callback(elf, data, 0x1472C8, 2, 0x148570)
    verify_string_load(elf, data, 0x14747C, 1, b"TRANSACTION_createSession")
    verify_callback(elf, data, 0x1474C8, 2, 0x14A21C)
    # This legacy session layout has no attribution tag between installer
    # and user. The end-position check precedes construction of a replacement.
    verify(0x14A454, 0x14A61C - 0x14A454, [
        0x14D598, imports["AParcel_readString"], imports["strcmp"],
        imports["AParcel_readInt32"], imports["AParcel_getDataPosition"],
        imports["AParcel_getDataPosition"], imports["AParcel_writeInt32"],
        imports["AParcel_writeInt32"], imports["AParcel_writeString"],
        0x14C538, imports["AParcel_writeString"], imports["AParcel_writeInt32"],
        imports["AParcel_setDataPosition"]])
    verify(0x147270, 0x60, [0x14C30C, 0x14C30C, 0x13CAF8])
    verify(0x147484, 0x4C, [0x14C30C, 0x13CAF8])
    registrations = sum(addr == 0x13CAF8 for addr in direct_calls(
        elf, data, 0x146E94, sizes[0x146E94]))
    if registrations != len(package_queries) + 2:
        raise ValueError(f"unexpected package registrar count {registrations}")
    print(f"  0x146e94 IPackageManager callbacks {registrations - 1}, IPackageInstaller 1")
    verify(0x1CFCA8, sizes[0x1CFCA8], [0x1BD3BC, 0x1BD3BC, 0x1D0480])
    verify(0x13CAF8, sizes[0x13CAF8], [0x13CCC8])
    verify(0x13CCC8, sizes[0x13CCC8], [0x1DE834])
    verify(0x1DDB48, sizes[0x1DDB48], [0x1DA63C, 0x1DA570, 0x1BD80C])
    verify(0x1DDBC4, sizes[0x1DDBC4], [0x1DACB8])
    verify(0x1DACB8, sizes[0x1DACB8], [0x1B0970, imports["AIBinder_transact"]])
    verify(0x1CD9E0, sizes[0x1CD9E0], [0x1CC18C, imports["AParcel_readString"],
           0x14BF50, imports["AParcel_writeString"], 0x1CDC2C, 0x1CDC2C,
           imports["AParcel_readString"], imports["AParcel_writeString"]])
    if not data.startswith(bytes.fromhex("48008052"), next(elf.address_offsets(0x1CDC0C))):
        raise ValueError("notifyDexLoad no longer selects rewritten forwarding")
    for pc, instruction in ((0x1DAF14, "00013fd6"), (0x1DAF20, "08050071"),
                            (0x1DAF44, "08090071")):
        if not data.startswith(bytes.fromhex(instruction), next(elf.address_offsets(pc))):
            raise ValueError(f"review endpoint callback return modes at {pc:#x}")
    verify(0x1CD478, sizes[0x1CD478], [imports["AParcel_readString"], 0x14BF50,
                                      imports["getuid"], 0x1CD5C8])
    for handler, writer in ((0x1CD664, 0x1CD79C), (0x1CD8A8, 0x1CD394)):
        verify(handler, sizes[handler], [imports["AParcel_readInt32"], imports["getuid"],
                                        0x14BF44, writer])
    verify(0x1CD79C, sizes[0x1CD79C], [imports["AParcel_setDataPosition"],
           imports["AParcel_writeInt32"], imports["AParcel_writeInt32"],
           imports["AParcel_writeString"], imports["AParcel_setDataPosition"]])
    for pc, code in ((0x1CF420, "e2031f2a 04000094"), (0x1CFC94, "22008052 e7fdff97")):
        if not data.startswith(bytes.fromhex(code), next(elf.address_offsets(pc))):
            raise ValueError(f"unexpected intent list selector at {pc:#x}")
    verify(0x1CF434, sizes[0x1CF434], [0x1CEAD8, 0x1CED5C, 0x1CEBEC, 0x14BF50,
           0x14BF50, 0x17FBB0, 0x17F1F4, 0x1CECA4, 0x1CEDA4, 0x17AA54,
           imports["strcmp"], imports["strcmp"], 0x1CEDEC, 0x156558, 0x1CC2F0])
    # resolveIntent consults the action index and the shared package's three arrays.
    verify(0x1CE554, sizes[0x1CE554], [0x1CEAD8, 0x1CEBEC, 0x14BF50,
           0x1CECA4, 0x1CED5C, 0x14BF50, 0x1CEDA4, 0x17E8EC, 0x17FBB0]
           + [0x17F1F4, 0x183D18] * 3 + [0x1CEDEC, 0x1CC2F0])
    verify(0x17E8EC, sizes[0x17E8EC], [imports["strcmp"]])
    # MAIN skips the activity action append. Check the parser, its consumer
    # and both limits on this index, separate from services and receivers.
    verify_string_load(elf, data, 0x19ED90, 1, b"android.intent.action.MAIN")
    verify(0x19ED90, 0x30, [imports["strcmp"], 0x1A04E0])
    verify(0x181248, 4, [0x19C460])
    for pc, code in ((0x19EDA0, "e8179f1a e8000037"),  # eq branches past append
                     (0x181390, "08408052"), (0x181500, "08028052")):
        if not data.startswith(bytes.fromhex(code), next(elf.address_offsets(pc))):
            raise ValueError(f"Unexpected activity action index at {pc:#x}")
    # JNIEnv::NewLocalRef (slot 25) on the global at 0x15a1278.
    local_ref = bytes.fromhex("086540f9 e00740f9 09a100d0 213d41f9 00013fd6")
    if not data.startswith(local_ref, next(elf.address_offsets(0x17FBE0))):
        raise ValueError("Unexpected shared package reference at 0x17fbe0")
    verify(0x1CEF00, sizes[0x1CEF00], [0x1CEAD8, 0x1CED5C, 0x1CEBEC,
           0x14BF50, 0x14BF50, 0x17FBB0, 0x17F1F4, 0x1CECA4, 0x183D18,
           0x1CEDA4, 0x17AA54, 0x1CEDEC, 0x1CC2F0])
    # NC1 reaches the IPackageManager registrar through 0x7f4ac / 0x13d118.
    verify(0x13D118, sizes[0x13D118], [0x146E94])
    # The package and application queries share a typed reply writer.
    for handler in (0x1479A0, 0x147DC8):
        verify(handler, sizes[handler], [imports["AParcel_readString"],
               imports["AParcel_readInt32"], imports["AParcel_readInt32"],
               0x14BF50, 0x17FBB0, 0x14A844])
    verify(0x14A844, sizes[0x14A844], [imports["AParcel_writeInt32"], 0x14C538,
                                      imports["AParcel_setDataPosition"]])
    # Both component-name readers expand a relative class name before
    # lookup. Service and provider share a reader with different selectors.
    for handler in (0x147670, 0x14A8AC):
        verify(handler, sizes[handler], [imports["AParcel_readString"]] * 2
               + [0x14BF50, 0x17FBB0, 0x183D18, 0x17F138, 0x17F370, 0x14A844])
    for pc, encoded in ((0x147814, "08b90071"), (0x14AAB8, "08b90071"),
                        (0x14800C, "e4031f2a 270a0094"), (0x14804C, "24008052 170a0094")):
        if not data.startswith(bytes.fromhex(encoded), next(elf.address_offsets(pc))):
            raise ValueError(f"review component query at {pc:#x}")
    verify(0x148060, sizes[0x148060], [imports["AParcel_readString"], 0x17FBB0,
           0x17FAB0, imports["strstr"], 0x17F138, 0x17F370, 0x14A844])
    # Single-component overrides are acknowledged but never persisted.
    for handler, writer, count in ((0x1474DC, 0x14A79C, 2), (0x147578, 0x14A7F8, 1)):
        verify(handler, sizes[handler], [imports["AParcel_readString"]] * 2 + [writer])
        verify(writer, sizes[writer], [imports["AParcel_writeInt32"]] * count
               + [imports["AParcel_setDataPosition"]])
    verify(0x148730, sizes[0x148730], [imports["AParcel_readString"],
           imports["AParcel_readInt32"], 0x14A79C])
    verify(0x149CE8, sizes[0x149CE8], [0x14ACCC, imports["AParcel_readString"],
           imports["AParcel_readInt32"], imports["AParcel_readInt32"],
           0x14AD08, 0x14AE48, 0x14BF50, 0x14BF50, 0x17FBB0, 0x17F1F4,
           0x14A79C, 0x14B018, 0x183D18, 0x14B1E8, 0x14A79C, 0x17F370,
           0x14BF44, 0x17F370, 0x14A844])
    # GetObjectArrayElement(services, 0) after checking the action and length.
    if not data.startswith(bytes.fromhex("08b542f9 a0035df8 e12f41f9 e2031f2a 00013fd6"),
                           next(elf.address_offsets(0x14A03C))):
        raise ValueError("review resolveService action fallback")
    for pc, encoded in ((0x1487A4, "e1031f2a fd070094 20008052"),
                        (0x14755C, "e1031f2a 8f0c0094 20008052"),
                        (0x147624, "750c0094 20008052"),
                        (0x14A7C8, "e1031f2a"), (0x14A820, "e1031f2a")):
        if not data.startswith(bytes.fromhex(encoded), next(elf.address_offsets(pc))):
            raise ValueError(f"review component setting response at {pc:#x}")


def inspect_framework_calls(root, elf, data, delta, cases):
    """Cross-check Ghidra function extents against direct BL sites in the APK."""
    index = root / "native/decompiled/libnative/INDEX.tsv"
    sizes = {}
    for row in index.read_text(encoding="utf-8").splitlines():
        address, _, size, status = row.split("\t")
        if status == "ok":
            sizes[int(address, 16) - delta] = int(size)

    def verify(start, length, expected):
        verify_calls(elf, data, start, length, expected)

    print("libnative Framework dispatch (direct calls in the reference only)")
    verify(0x198D24, sizes[0x198D24], [0x17DADC])
    verify(0x198934, sizes[0x198934], [0x1989C8, 0x13CDC4])
    verify(0x198A44, sizes[0x198A44], [0x198BC4, 0x197B0C, 0x198838,
           0x198BC4, 0x17DA54, 0x17DAB8])
    verify(0x17DAB8, sizes[0x17DAB8], [0x17D94C])
    verify_string_load(elf, data, 0x17D9DC, 2, b"engineHideLater")
    verify(0x17DA2C, 4, [0x17AA90])
    # Reference globals 0x16ca994 (claim) and 0x16ca998 (completion).
    # Verify their stores and the zero guard, not just the reachable calls.
    for pc, code in (
            (0x198D48, "88a900d0 1f9509b9 89a900d0 28008052 289909b9"),  # arm
            (0x19899C, "28008052 89a900d0 289509b9"),  # claimed
            (0x198B8C, "88a900d0 089949b9 08010071 e8179f1a e8000037"),  # skip if zero
            (0x198BA4, "88a900d0 1f9909b9"),  # consumed
            (0x17DA28, "832580d2")):  # delay in x3
        if not data.startswith(bytes.fromhex(code), next(elf.address_offsets(pc))):
            raise ValueError(f"unexpected stub reentry sequence at {pc:#x}")
    print("  Activity launch claim and completion stores verified, hide delay 300 ms")
    # Ghidra 0x28d300 registers ActivityResultItem.obtain and then the
    # constructor. Resolve the actual signature strings in the APK, not
    # the abbreviated PTR_s_ labels emitted by DecompileAll.java.
    verify(0x18D300, sizes[0x18D300], [0x18E028, 0x18E2E4] * 4)
    # Same-class reuse through the owner table and Framework client.
    verify(0x18C324, sizes[0x18C324], [0x18CC70, 0x18AD70, 0x193B30,
                                      0x18BDF0, 0x18B758, 0x18BDF0])
    for source, target in ((0x18BDF0, 0x1589E0), (0x1589E0, 0x157994),
                           (0x157994, 0x156B38), (0x156B38, 0x193198),
                           (0x193198, 0x192CEC)):
        verify(source, sizes[source], [target])
    verify(0x192CEC, sizes[0x192CEC], [0x19201C, 0x190F04, 0x1910C8, 0x191290])
    intent_signatures = {
        0x255928: b"(Ljava/util/List;ZZ)", 0x255930: b"(Ljava/util/List;Z)",
        0x255938: b"(Ljava/util/List;)", 0x255940: b"",
        0x255948: b"(Landroid/os/IBinder;Ljava/util/List;Z)V",
        0x255950: b"(Landroid/os/IBinder;Ljava/util/List;)V",
    }
    expected_signatures = {
        0x255958: b"(Ljava/util/List;)",
        0x255960: b"(Ljava/util/List;Z)",
        0x255970: b"(Landroid/os/IBinder;Ljava/util/List;)V",
    }
    # PauseActivityItem factory prefixes and constructor descriptors
    # registered by the same reference function. 0x2558b0 is a sentinel.
    pause_signatures = {
        0x255888: b"(ZZIZZ)", 0x255890: b"(ZZIZ)",
        0x255898: b"(Landroid/os/IBinder;ZZIZZ)",
        0x2558A0: b"(Landroid/os/IBinder;ZZIZ)", 0x2558A8: b"()",
        0x2558B8: b"(Landroid/os/IBinder;ZZZZ)V",
        0x2558C0: b"(Landroid/os/IBinder;ZZZ)V",
        0x2558C8: b"(Landroid/os/IBinder;Z)V",
        0x2558D0: b"(Landroid/os/IBinder;)V",
    }
    prefix = b"(Landroid/content/Intent;ILjava/lang/String;Landroid/os/Bundle;"
    receiver_signatures = {
        0x2552D0: prefix + b"ZZLandroid/os/IBinder;I)V",
        0x2552D8: prefix + b"ZLandroid/os/IBinder;I)V",
        0x2552E0: prefix + b"ZZLandroid/os/IBinder;II)V",
        0x2552E8: prefix + b"ZZLandroid/os/IBinder;IILandroid/content/pm/ActivityInfo;)V",
    }
    expected_slots = expected_signatures | pause_signatures | receiver_signatures | intent_signatures
    signatures = {}
    for relocation in elf.get_section_by_name(".rela.dyn").iter_relocations():
        slot = relocation["r_offset"]
        if slot in expected_slots:
            start = next(elf.address_offsets(relocation["r_addend"]))
            signatures[slot] = data[start:data.index(b"\0", start)]
    for name, expected in (("NewIntentItem", intent_signatures),
                           ("NC13 ActivityResultItem", expected_signatures),
                           ("NC14 PauseActivityItem", pause_signatures),
                           ("ReceiverData constructor", receiver_signatures)):
        actual = [signatures.get(slot) for slot in expected]
        if actual != list(expected.values()):
            raise ValueError(f"review {name} descriptors: {actual}")
        print(f"  {name} descriptors:", *(s.decode() for s in actual))
    # A BL target inventory alone cannot tell which mode NC22 requests.
    # mov w4,wzr; mov x5,xzr; bl 0x17afe4. The selector then loads the
    # saved w4 and branches past scheduleCreateService only if nonzero.
    for pc, instructions in (
            (0x17BD58, "e4031f2a e5031faa a1fcff97"),
            (0x17B00C, "a4431db8"),
            (0x17B15C, "a8435db8 08010071 e8079f1a 28020037"),
            (0x17B1A4, "77630094")):
        expected = bytes.fromhex(instructions)
        offset = next(elf.address_offsets(pc))
        if data[offset:offset + len(expected)] != expected:
            raise ValueError(f"review reference service creation mode at {pc:#x}")
    print("  NC22 first CREATE selects mode zero (scheduleCreateService)")
    # START completion and shared STOP use the same record version.
    verify(0x1C3510, sizes[0x1C3510], [0x198548])
    verify(0x198548, sizes[0x198548], [0x16C61C])
    verify(0x16C61C, sizes[0x16C61C], [0x16C44C, 0x16C568, 0x1A2848])
    verify(0x1C0594, sizes[0x1C0594], [0x1A2094, 0x1A28AC])
    verify(0x198EA0, sizes[0x198EA0], [0x1A2960, 0x198070])
    verify(0x198070, sizes[0x198070], [0x1969BC, 0x16D850])
    verify(0x16D850, sizes[0x16D850], [0x16C44C, 0x16DAD0, 0x17BEE4])
    verify(0x17BEE4, sizes[0x17BEE4], [0x17BC20, 0x17B9E8])
    verify(0x17B9E8, sizes[0x17B9E8], [0x17BAE0, 0x17AFAC])
    verify(0x17AFAC, sizes[0x17AFAC], [0x17ACE4])
    for writer in (0x1A2848, 0x1A28AC):
        verify(writer, sizes[writer], [0x1A1EF0, 0x1A1978, 0x1A19B8])
    for pc, words in ((0x1A1998, "09110091"), (0x1A19A0, "08010032"),
                      (0x1A19D8, "09110091"), (0x1A19E0, "08010032 08050011"),
                      (0x1A2890, "28b50cb9"), (0x1A291C, "00f13291"),
                      (0x1A2944, "28b90cb9"), (0x1A2A38, "08b94cb9"),
                      (0x1A2A4C, "03f13291")):
        expected = bytes.fromhex(words)
        offset = next(elf.address_offsets(pc))
        if data[offset:offset + len(expected)] != expected:
            raise ValueError(f"review service receipt and stop fields at {pc:#x}")
    print("  Verified service version +4, START +0xcb4, STOP +0xcb8/+0xcbc")
    verify(cases[1], cases[13] - cases[1], [0x1A6728])
    # NC1 uses getProcName to select receiver rows. Each row supplies the
    # actual filter actions. The getter reads process at slot offset 0x128.
    # All four lookups use the same slot reader. A nonempty value also
    # reaches the conditional PID refresh, independently of guest binding.
    for getter in (0x1A3B50, 0x1A3DC0, 0x1A3E18, 0x1A3E70):
        verify(getter, sizes[getter], [0x1A3BA8])
    verify(0x1A3BA8, sizes[0x1A3BA8], [0x1A18EC, 0x1A1B78, 0x1A4B60, 0x1A4D20])
    verify(0x1A3050, sizes[0x1A3050], [0x1A4B60, 0x1A4BBC, 0x1A4D20, 0x1A4BBC, 0x1A4D20])
    verify(0x1A4B60, sizes[0x1A4B60], [0x1A4900, 0x1A4960])
    # The client PID/start fields are conditional on the isolation flag.
    # The stat reader counts from the state after the parenthesized comm.
    for pc, word in ((0x1A3A70, 0x9106A108),  # isolation string +0x1a8
                     (0x1A4D50, 0xB9401908),  # flag +0x18
                     (0x1A4DAC, 0x91007109),  # PID +0x1c
                     (0x1A4DC4, 0x91008108),  # start +0x20
                     (0x1A53A8, 0x71005108)):  # field 20 after comm
        if struct.unpack_from("<I", data, next(elf.address_offsets(pc)))[0] != word:
            raise ValueError(f"review worker identity at {pc:#x}")
    verify(0x1A4D20, sizes[0x1A4D20], [0x1A5208])
    verify(0x1A54D8, sizes[0x1A54D8], [0x1A5454])
    # The act and rcv predicates select the first and last record banks.
    verify(0x1A18EC, sizes[0x1A18EC], [0x1A4900, 0x1A4960])
    verify(0x1A1B78, sizes[0x1A1B78], [0x1A49C0])
    # This is separate from guest Context.registerReceiver calls.
    # Independent entry paths in 1.6. BL sites prove reachability only,
    # not that a role or runtime condition selects a branch on this device.
    verify(0x7CA50, sizes[0x7CA50], [0x1A5FFC, 0x1A6140, 0x233B94, 0x233C80,
                                    0x1A5FFC, 0x1A6274, 0x1A6140, 0x7C9FC])
    verify(0x1A6728, sizes[0x1A6728], [0x7F4AC, 0x1E0A5C, 0x1AF380, 0x183E68])
    verify(0x7F4AC, sizes[0x7F4AC], [0x7EAB4, 0x13D118])
    verify(cases[15], cases[23] - cases[15], [0x1BCCF4])
    verify(cases[16], cases[15] - cases[16], [0x1BBFF4])
    # The incoming Framework bind can take the numbered renderer route
    # only when the per-package WebView option is set. NC16 itself is
    # downstream of that choice. Verify the config reset, parser and read.
    verify(0x1C1A78, sizes[0x1C1A78], [0x1BB5E0])
    verify(0x1C1A78, sizes[0x1C1A78],
           [0x17DAE8, 0x196CEC, 0x196B0C, 0x17E0A0, 0x14C30C, 0x1AD7D4])
    verify(0x1BB5E0, sizes[0x1BB5E0], [0x1BBED0, 0x1BBEE8])
    verify(0x1BBED0, sizes[0x1BBED0], [0x1884FC])
    # Prefix length, clear BIND_EXTERNAL_SERVICE (bit 31), skip prefix,
    # compare parsed suffix with 3 and clamp to the last manifest slot.
    for pc, opcode in ((0x1BB6D8, "020680d2"), (0x1BBB8C, "08f96092"),
                       (0x1BBEF4, "08c10091"), (0x1BBFC0, "080d0071"), (0x1BBFD0, "68008052")):
        if not data.startswith(bytes.fromhex(opcode), next(elf.address_offsets(pc))):
            raise ValueError(f"unexpected renderer routing instruction at {pc:#x}")
    print("  ELF renderer prefix length 48, external flag removal and slot clamp verified")
    verify(0x1887E8, sizes[0x1887E8], [0x188950, 0x1889A4, 0x188A74])
    for pc, opcode in ((0x188D2C, "280901b9"), (0x1BBEDC, "000841b9")):
        if not data.startswith(bytes.fromhex(opcode), next(elf.address_offsets(pc))):
            raise ValueError(f"unexpected renderer option access at {pc:#x}")
    print("  ELF renderer config +0x108 store/read verified")
    verify(0x1BBFF4, sizes[0x1BBFF4], [0x14DE8C] * 3 + [0x1BCCF4, 0x1BCA38])
    # MOV/STR of capacities to SP+0x40/0x30, then LDR X4 for each getStringExtra helper.
    for pc, opcode in ((0x1BC070, "022080d2e22300f9"), (0x1BC088, "020880d2e21b00f9"),
                       (0x1BC0AC, "e42340f9"), (0x1BC0C8, "e41b40f9"), (0x1BC0E4, "e42340f9")):
        if not data.startswith(bytes.fromhex(opcode), next(elf.address_offsets(pc))):
            raise ValueError(f"unexpected NC16 extra capacity at {pc:#x}")
    print("  ELF NC16 package/profile/service capacities 256/64/256 verified")
    verify(0x1BCCF4, sizes[0x1BCCF4], [0x1BCF38, 0x1BD2A4, 0x7EAB4, 0x1BD2EC,
                                       0x13A9F8, 0x13ABB4, 0x9446C])
    verify(0x7EAB4, sizes[0x7EAB4], [0x80D50, 0x194A9C, 0x1887E8, 0x7EFEC, 0x7E238])
    # Base, path loop and descriptor layer all use the same installer.
    verify(0x233C80, sizes[0x233C80], [0x23502C] * 3)
    # Image ownership check and install-directory lookups in the original
    # path translator. These are static call sites, not a runtime trace.
    verify(0x1EC4E8, sizes[0x1EC4E8], [0x1ED2B8, 0x1ED47C, 0x1ED47C, 0x1ED47C])
    # Ghidra names the ApplicationPackageManager field DAT_00124b3e.
    pos = next(elf.address_offsets(0x24B3E))
    if data[pos:pos + 4] != b"mPM\0":
        raise ValueError("Unexpected ApplicationPackageManager field")
    # ActivityThread.sPackageManager read, replacement and identity checks.
    # Resolve the actual parcel imports instead of treating a transaction
    # name as proof of the handler's behavior. ARM64 PLT0 occupies 32 bytes.
    symbols = elf.get_section_by_name(".dynsym")
    first = elf.get_section_by_name(".plt")["sh_addr"] + 32
    imports = {symbols.get_symbol(r["r_info_sym"]).name: first + i * 16
               for i, r in enumerate(elf.get_section_by_name(".rela.plt").iter_relocations())}
    verify(0x1E0A5C, sizes[0x1E0A5C], [0x1CB740])
    # The instance endpoint follows global read-back. Verify both field
    # accesses and the second read, not only the two identity comparisons.
    verify(0x1CB740, sizes[0x1CB740], [
        0x1DE994, 0x1CB728, 0x1CB728, imports["AIBinder_toJavaBinder"], 0x94184,
        0x931E8, 0x93170, 0x931E8, 0x15651C,
        0x194EA0, 0x93CAC, 0x15BF40, 0x15BD30, 0x15BF40, 0x15651C,
    ])
    # Notification registration resolves two transaction IDs. Check the
    # actual ADRP/ADD string arguments, including cancelAll's output owner.
    verify(0x13D118, sizes[0x13D118], [0x140FE4])
    verify(0x140FE4, sizes[0x140FE4], [0x14C30C] * 2 + [0x13CAF8] * 2)
    verify(0x1411E4, sizes[0x1411E4], [0x14BF50, 0x141398, 0x243260])
    # getContentProvider registration and ContentProviderHolder decoding.
    verify(0x13D118, sizes[0x13D118], [0x1428B4])
    verify(0x1428B4, sizes[0x1428B4], [0x242DE0, 0x14C30C, 0x13CAF8, 0x13CAF8])
    inspect_interface_tables(elf, data, sizes)
    verify(0x1C5428, sizes[0x1C5428], [0x1BD3BC, 0x14C30C, 0x150448, 0x1B0EA0])
    verify(0x1BEA34, sizes[0x1BEA34], [0x984F8] * 3)
    # NC1 resolves registerContentObserver but registers a wildcard callback.
    # Follow its URI check independently of the transaction name.
    verify(0x13D118, sizes[0x13D118], [0x1419D8])
    verify(0x1419D8, sizes[0x1419D8], [0x14C30C, 0x13CAF8])
    if not data.startswith(bytes.fromhex("01008012 1f2003d5 82000010"),
                           next(elf.address_offsets(0x141A04))):
        raise ValueError("review IContentService wildcard and callback")
    verify(0x141A1C, sizes[0x141A1C], [
        0x141ADC, imports["AParcel_writeInt32"], imports["AParcel_setDataPosition"]])
    verify(0x141ADC, sizes[0x141ADC], [imports["AParcel_setDataPosition"],
           imports["AParcel_readInt32"], imports["AParcel_readInt32"], imports["AParcel_readString"],
           imports["AParcel_readInt32"], imports["AParcel_readString"], imports["strstr"],
           imports["strcspn"], imports["strncmp"]])
    # The reference edits legacy NetworkInfo replies. Neither handler
    # establishes coverage of the modern getNetworkCapabilities query.
    verify(0x13D118, sizes[0x13D118], [0x144D80])
    verify(0x144D80, sizes[0x144D80], [0x14C30C, 0x13D1F8] * 4)
    for pc, handler in ((0x144DCC, 0x144EA4), (0x144E0C, 0x145028),
                        (0x144E4C, 0x1452FC), (0x144E8C, 0x1452FC)):
        # ADR x2, handler directly before each registrar call.
        if struct.unpack_from("<I", data, next(elf.address_offsets(pc)))[0] != (
                0x10000002 | ((handler - pc) >> 2) << 5):
            raise ValueError(f"review connectivity handler at {pc:#x}")
    for handler, count in ((0x144EA4, 1), (0x145028, 2)):
        verify(handler, sizes[handler], [imports["AParcel_setDataPosition"]]
               + [imports["AParcel_readInt32"]] * count + [0x14D598, 0x145678]
               + [imports["AParcel_writeInt32"]] * count + [0x14C538, imports["AParcel_setDataPosition"]])
    # NC1 counts successful receiver registrations, not just filters built.
    # The transaction and the first reply word must both be zero. Missing
    # and unreadable replies retain distinct nonzero status values.
    verify(0x1AF380, sizes[0x1AF380], [0x1B00B4, 0x1B0220, 0x14C30C, 0x1AC8FC,
                                      0x1AE2C8, imports["AParcel_setDataPosition"],
                                      imports["AParcel_readInt32"], imports["AParcel_delete"]])
    verify(0x1B0488, sizes[0x1B0488], [imports["AParcel_writeStrongBinder"],
                                      imports["AParcel_writeString"], imports["AParcel_writeStrongBinder"],
                                      0x1ACED4, 0x14C538, imports["AParcel_writeString"],
                                      imports["AParcel_writeInt32"], imports["AParcel_writeInt32"]])
    # Even zero successes skip the alternate registration loop. Only
    # a negative return falls through to the call at 0x1a7038.
    for pc, words in ((0x1A7014, "db200094 08000071 e8b79f1a 08010037"),
                      (0x1A7038, "8c73ff97"),
                      (0x1AFF80, "42280010"),  # request writer 0x1b0488
                      (0x1AFF88, "e03f00b9 c87c8012 e83b00b9"),
                      (0x1AFF94, "e83f40b9 08010071 e8079f1a e8020037"),
                      (0x1AFFA8, "e82340f9 080100f1 e8179f1a 48020037"),
                      (0x1AFFCC, "e1e30091 b04c0294 08000071 e8179f1a a8000037"),
                      (0x1AFFE4, "a87c8012 e83b00b9"),
                      (0x1AFFFC, "e83f40b9 08010071 e8079f1a e8000037 01000014"),
                      (0x1B0010, "e83b40b9 08010071 e8179f1a 68000037 01000014 05000014"),
                      (0x1B0028, "a80357b8 08050011 a80317b8")):
        if not data.startswith(bytes.fromhex(words), next(elf.address_offsets(pc))):
            raise ValueError(f"review NC1 receiver registration status at {pc:#x}")
    verify(0x1C9920, sizes[0x1C9920], [0x1C9ACC, 0x150448, 0x150B28, 0x150448,
                                      0x150B28, 0x1BD3BC, 0x150448, 0x150B28])
    verify(0x1C6080, sizes[0x1C6080], [0x1AD87C, imports["AParcel_writeInt32"],
                                      imports["AParcel_writeInt32"], imports["AParcel_setDataPosition"]])
    for pc, words in ((0x1C6110, "e1031f2a e10700b9"), (0x1C611C, "e10740b9"), (0x1C6128, "e10740b9")):
        if not data.startswith(bytes.fromhex(words), next(elf.address_offsets(pc))):
            raise ValueError(f"review getActivityOptions reply at {pc:#x}")
    # The IAM reply registrar looks up a descriptor/code pair. A hit
    # returns the existing entry without falling through to allocation.
    verify(0x1B0EA0, sizes[0x1B0EA0], [0x1B0BDC])
    verify(0x1B0BDC, sizes[0x1B0BDC], [0x1B09FC, 0x1513CC])
    verify(0x1B09FC, sizes[0x1B09FC], [0x151118, imports["strcmp"]])
    for pc, encoded in (
            (0x1B0A94, "086140b9"),  # read transaction code at +0x60
            (0x1B0C78, "e00300f9 e80340f9 080100f1 e8179f1a a8000037"
                       " 01000014 e80340f9 a8831ff8 1b000014"),  # reuse on hit
            (0x1B0CAC, "039180d2"),  # allocate 0x488 on miss
            (0x1B0CF4, "286100b9"),  # save transaction code
            (0x1B0F24, "283902f9")):  # store callback at +0x470
        if not data.startswith(bytes.fromhex(encoded), next(elf.address_offsets(pc))):
            raise ValueError(f"review IAM reply registration at {pc:#x}")
    print("  IAM reply callback uses an existing descriptor/code slot on hit")
    # getContentProvider inspects the reply status before decoding the holder,
    # then locates the provider Binder in the same parcel.
    verify(0x1BE290, sizes[0x1BE290], [
        imports["AParcel_setDataPosition"], imports["AParcel_readInt32"],
        0x1AD8D4, imports["AParcel_getDataPosition"], 0x1BEA34, imports["AParcel_setDataPosition"],
        0x14D598, 0x15BF40, 0x15BF40, 0x15BF40, 0x93CAC, 0x1545B8, 0x1DF620,
        imports["AParcel_setDataPosition"], imports["AParcel_readStrongBinder"],
        0x1AD8D4, 0x1DF584, 0x1DF7CC,
    ])
    # Nonzero reply status goes to parcel copy and returns before the
    # holder decoder. A valid transport goes through an authority lookup.
    verify(0x1AD8D4, sizes[0x1AD8D4], [0x1ACED4, 0x1ACED4, 0x1AD128])
    verify(0x1DF584, sizes[0x1DF584], [0x1DF32C])
    verify(0x1DF32C, sizes[0x1DF32C], [0x1CAD10, imports["strcmp"], 0x1DA63C, 0x1DA9F4])
    verify(0x1DA63C, sizes[0x1DA63C], [imports["AIBinder_Class_define"],
           0x1DBFE8, imports["AIBinder_new"]])
    verify(0x1DA1CC, sizes[0x1DA1CC], [imports["AIBinder_getUserData"], 0x1DA3B0, 0x1DA458])
    for pc, encoded in (
            (0x1BE38C, "a8c35bb8 08010071 e8179f1a e8000037 01000014 "
                       "a0035df8 a1835df8 4bbdff97 a0c31fb8 9c010014"),
            (0x1DF410, "080100f1 e8079f1a 28080037 01000014 28a900f0 085144b9 "
                       "08410071 e8a79f1a 88000037 01000014 bf831ff8 4c000014 003080d2")):
        if not data.startswith(bytes.fromhex(encoded), next(elf.address_offsets(pc))):
            raise ValueError(f"review provider reply branch at {pc:#x}")
    print("  getContentProvider copies error replies and checks a 16-entry limit on authority insertion")
    # One syscall site with two alternative prctl installation branches.
    # This checks the reference sites only. Runtime scope needs device logs.
    verify(0x23502C, sizes[0x23502C],
           [imports["prctl"], imports["syscall"], imports["prctl"], imports["prctl"]])
    # The shared rebind helper derives a library directory from the APK
    # when needed and extends the process environment.
    verify(0x7EAB4, sizes[0x7EAB4], [imports["strrchr"], imports["getenv"], imports["setenv"]])
    # Both paths resolve ActivityInfo through the same JNI cache.
    verify(0x193F4C, sizes[0x193F4C], [0x190308])
    verify(0x190308, sizes[0x190308], [0x18E57C, 0x193EB4])
    # Ghidra omits x2/x3 on the ActivityInfo field lookup. Check the
    # ADRP/ADD pair for "flags", its cache store and both SetIntField calls.
    for pc, words in (
            (0x2676E, "666c61677300"),
            (0x848F4, "02fdffd0 42b81d91 e23700f9 a3fcfff0 638c0d91 e34b00f9 "
                      "0e070094 e11b40f9 e34b40f9 e85b42f9 008d09f9"),
            (0x190670, "08b541f9 a0035ff8 a1835bf8 a2835af8 a9035ab8 23010332 00013fd6"),
            (0x190730, "08b541f9 a0035ff8 a18359f8 89a900d0 222547f9 03408052 00013fd6")):
        if not data.startswith(bytes.fromhex(words), next(elf.address_offsets(pc))):
            raise ValueError(f"review receiver metadata at {pc:#x}")
    print("  Receiver writes ApplicationInfo.flags |= 0x20000000 and ActivityInfo.flags = 0x200")
    # Only a constructor miss falls through to the scheduleReceiver helper.
    # The reference zeroes a 0x40-byte ScheduleArgs then stores Intent and
    # ActivityInfo. XRDroid additionally preserves live ordered result data.
    verify(0x17C560, sizes[0x17C560], [0x93C68])
    verify(0x1948E0, sizes[0x1948E0], [imports["memset"], 0x193F80])
    for pc, words in (
            (0x17C0D8, "22010094 a0031df8 a8035df8 080100f1 e8079f1a 08030037"),
            (0x17C100, "935f0094 a0831cf8 a0035ff8 a1835ef8 a2835cf8 f3610094"),
            (0x1948F8, "e0230091 e00300f9 e1031f2a 020880d2 1ab90294 e20340f9 "
                       "a8035ff8 e80700f9 a8835ef8 e80b00f9")):
        if not data.startswith(bytes.fromhex(words), next(elf.address_offsets(pc))):
            raise ValueError(f"review ReceiverData fallback at {pc:#x}")
    print("  ReceiverData constructor miss selects scheduleReceiver with Intent and ActivityInfo")
    # Receiver parser clamps each row to 16 actions before writing the
    # count at 0x1360270. The lookup compares 128-byte entries in 2048-byte
    # action rows and indexes the winning 256-byte class row.
    verify(0x17E794, sizes[0x17E794], [imports["strcmp"]])
    for pc, words in (
            (0x181B50, "e85f47b9 08410071 e8c79f1a a8000037 01000014 08028052 "
                       "e8b300b9 04000014 e85f47b9 e8b300b9 01000014 e8b340b9 "
                       "e85b07b9 e85b47b9 ea7387b9 e98e00f0 29c10991 28792ab8"),
            (0x17E810, "29c10991 29796ab8 0801096b"),
            (0x17E82C, "088f00d0 08c12991 082d098b e90b80b9 001d098b "
                       "e10b40f9 a7110394 08000071 e8079f1a e8020037"),
            (0x17E880, "089700d0 08c12991 0821098b e80300f9 04000014")):
        if not data.startswith(bytes.fromhex(words), next(elf.address_offsets(pc))):
            raise ValueError(f"review receiver action table at {pc:#x}")
    print("  receiver lookup: 16 actions per row, strides 0x800 / 0x80 / 0x100")
    # Pending stub Intent check precedes decoding the system finish.
    # The callback address is passed through ADR x0, not a BL target.
    verify(0x1C4124, sizes[0x1C4124], [0x1987D0, 0x13CDC4, imports["AParcel_readStrongBinder"]])
    # 0x13cdc4 synchronizes with a detached worker on the normal path.
    # There are also indirect inline calls for reentry and thread failure.
    for start, names in (
            (0x13CDC4, ("pthread_mutex_lock", "pthread_create", "pthread_detach",
                        "pthread_mutex_unlock", "pthread_cond_broadcast", "pthread_cond_wait",
                        "pthread_mutex_unlock")),
            (0x13CF78, ("pthread_mutex_lock", "pthread_cond_wait", "pthread_cond_broadcast"))):
        verify(start, sizes[start], [imports[name] for name in names])
        print(f"  callback worker {start:#x} imports", *names)
    # Check the wait predicate and JNI local frame around the indirect
    # callback. A pthread import inventory cannot establish either one.
    for pc, words in (
            (0x13CF34, "089100b0 087d47f9 080100b4"),  # callback slot, cbz
            (0x13CF54, "e7190494 f7ffff17"),           # wait, branch back
            (0x13D060, "084d40f9 01088052 00013fd6"),  # PushLocalFrame(64)
            (0x13D0AC, "00013fd6 a8c35db8 88010034"),  # callback, check frame
            (0x13D0D4, "085140f9 e1031faa 00013fd6"),  # PopLocalFrame(null)
            (0x13D0E4, "09910090 e8031faa 287d07f9 00910090 00203c91 92180494")):
        if not data.startswith(bytes.fromhex(words), next(elf.address_offsets(pc))):
            raise ValueError(f"review native callback synchronization at {pc:#x}")
    print("  callback worker uses a 64-reference frame and clears the slot before waking waiters")
    verify(0x1987D0, sizes[0x1987D0], [0x17D314])
    verify(0x17D314, sizes[0x17D314], [0x17C948])
    verify(0x17C948, sizes[0x17C948], [0x931E8, 0x930CC, 0x931B4])
    verify(0x1C4640, sizes[0x1C4640], [0x1987F4])
    verify(0x1987F4, sizes[0x1987F4], [0x1979C4, 0x194EA0, 0x17D338])
    verify(0x17D338, sizes[0x17D338], [0x17CA14])
    # finishReceiver looks up the guest LoadedApk loader for readBundle.
    # This path does not imply a thread context loader assignment.
    verify(0x1C4124, sizes[0x1C4124], [0x195994, 0x14DB10, 0x14DA14])
    # Verify both arguments, not just call order. The loader in x0 moves
    # into x2 for readBundle. Its return value survives the parcel lookup
    # in [sp,#0x98] and is reloaded into x2 for writeBundle.
    flow = bytes.fromhex(
        "3e45ff97 e10f40f9 e20300aa e01340f9 9925fe97 e04f00f9 "
        "a8835bf8 e81700f9 a0035cf8 85a2ff97 e10300aa e01740f9 e24f40f9 5125fe97")
    offset = next(elf.address_offsets(0x1C449C))
    if data[offset:offset + len(flow)] != flow:
        raise ValueError("review finishReceiver loader and Bundle arguments")
    print("  finishReceiver passes loader to readBundle and its result to writeBundle")
    verify(0x195994, sizes[0x195994], [0x195B34])
    verify(0x195B34, sizes[0x195B34], [0x14BF44, 0x196C54, 0x196C54,
                                      0x196C54, imports["strcmp"], 0x196C54])
    verify(0x14DB10, sizes[0x14DB10], [0x14C81C, 0x14C978])
    verify(0x14DA14, sizes[0x14DA14], [0x14C81C, 0x14C978])
    # Both registration variants inspect the caller package, forward the
    # original caller Binder and copy the remaining transaction payload.
    verify(0x1BECF0, sizes[0x1BECF0], [
        imports["AParcel_readStrongBinder"], imports["AParcel_readString"], 0x14BF50,
        imports["AParcel_writeStrongBinder"], imports["AParcel_writeString"], 0x1AD0F0])
    for handler, calls in (
            (0x1BDDE4, ("AParcel_readStrongBinder", "AIBinder_decStrong", "AParcel_writeInt32")),
            (0x1C4124, ("AParcel_readStrongBinder", "AParcel_writeStrongBinder",
                        "AParcel_readInt32", "AParcel_writeInt32", "AParcel_readString",
                        "AParcel_writeString", "AParcel_readInt32", "AParcel_writeInt32",
                        "AParcel_readInt32", "AParcel_writeInt32", "AParcel_getDataPosition"))):
        verify(handler, sizes[handler], [imports[name] for name in calls])
        print(f"  receiver {handler:#x} imports", *calls)
    # publishContentProviders forwards the caller Binder, then reads
    # and writes each typed list entry. This is distinct from acquisition.
    verify(0x1C3C80, sizes[0x1C3C80], [
        imports["AParcel_readStrongBinder"], imports["AParcel_writeStrongBinder"],
        imports["AParcel_readInt32"], imports["AParcel_writeInt32"], 0x14D598, 0x14C538])
    if not data.startswith(bytes.fromhex("08010871"), next(elf.address_offsets(0x1C3F74))):
        raise ValueError("review reference provider list count comparison")
    print("  publishContentProviders compares count with 512 and processes typed entries")
    # Foreground promotion resolves the registered Binder, obtains the
    # slot, constructs the host component and writes the typed objects.
    verify(0x1C468C, sizes[0x1C468C], [0x1A66B4, 0x1A66B4, 0x17E684,
            0x1A66B4, 0x9313C, 0x9313C, 0x14D24C, 0x14D24C])
    verify(0x17E684, sizes[0x17E684], [0x243210])
    inspect_package_queries(elf, data, sizes, imports)
    for pc, reg, handler in (
            (0x1DA6A4, 3, 0x1DA1CC),
            (0x1C54B4, 2, 0x1BE290), (0x1C41D4, 0, 0x1C4640),
            (0x13CE54, 2, 0x13CF78)):
        verify_callback(elf, data, pc, reg, handler)
    for pc, reg, value in (
            (0x83484, 2, b"writeTypedObject"),
            (0x8348C, 3, b"(Landroid/os/Parcelable;I)V"),
            (0x194924, 1, b"scheduleReceiver"),
            (0x818A4, 1, b"android/os/BinderProxy"),
            (0x8254C, 2, b"mNativeData"),
            (0x82554, 3, b"J"),
            (0x84764, 2, b"getPackageManager"),
            (0x8476C, 3, b"()Landroid/content/pm/PackageManager;"),
            (0x84CB4, 2, b"getApplicationInfo"),
            (0x84CBC, 3, b"(Ljava/lang/String;I)Landroid/content/pm/ApplicationInfo;"),
            (0x83FA0, 2, b"handleBindApplication"),
            (0x83FA8, 3, b"(Landroid/app/ActivityThread$AppBindData;)V"),
            (0x83FC4, 2, b"handleCreateService"),
            (0x83FCC, 3, b"(Landroid/app/ActivityThread$CreateServiceData;)V"),
            (0x8447C, 2, b"getApplicationInfo"),
            (0x84488, 3, b"()Landroid/content/pm/ApplicationInfo;"),
            (0x84944, 2, b"theme"),
            (0x84960, 2, b"packageName"),
            (0x84990, 2, b"processName"),
            (0x849D4, 2, b"targetActivity"),
            (0x849F4, 2, b"screenOrientation"),
            (0x84A14, 2, b"configChanges"),
            (0x1BF03C, 8, b"com.vdesk"),
            (0x1C4F74, 2, b"com.sanbuff.stub.StubServiceSvc%d"),
            (0x1C4FBC, 1, b"com.vdesk"),
            (0x1C3FF0, 2, b"android/app/ContentProviderHolder"),
            (0x1C3FF8, 3, b"CREATOR"),
            (0x1C5450, 1, b"TRANSACTION_getContentProvider"),
            (0x1C547C, 1, b"TRANSACTION_getContentProvider"),
            (0x1C54A8, 0, b"android.app.IActivityManager"),
            (0x1419E0, 0, b"android/content/IContentService$Stub"),
            (0x1419E8, 1, b"TRANSACTION_registerContentObserver"),
            (0x141BA0, 1, b"://"),
            (0x141BEC, 1, b"/?"),
            (0x141C24, 1, b"com.vdesk"),
            (0x1428C0, 8, b"com/android/internal/app/IAppOpsService$Stub"),
            (0x144D8C, 8, b"android/net/IConnectivityManager$Stub"),
            (0x144D9C, 1, b"TRANSACTION_getActiveNetworkInfo"),
            (0x144DDC, 1, b"TRANSACTION_getAllNetworkInfo"),
            (0x144E1C, 1, b"TRANSACTION_getProxyForNetwork"),
            (0x144E5C, 1, b"TRANSACTION_getGlobalProxy"),
            (0x14573C, 1, b"WIFI"),
            (0x1458DC, 1, b"CONNECTED"),
            # x2 and x3 supply the method name and descriptor to the JNI cache.
            (0x84718, 2, b"sLastStub"),
            (0x84720, 3, b"Lcom/sanbuff/stub/StubReceiverBase;"),
            (0x84740, 2, b"sLastIntent"),
            (0x829EC, 3, b"(Landroid/content/Intent;)V"),
            (0x8270C, 3, b"(Ljava/lang/String;Ljava/lang/String;)V"),
            (0x82820, 2, b"setComponent"),
            (0x82828, 3, b"(Landroid/content/ComponentName;)Landroid/content/Intent;"),
            (0x82C14, 2, b"getClassLoader"),
            (0x82C1C, 3, b"()Ljava/lang/ClassLoader;"),
            (0x834F4, 2, b"writeBundle"),
            (0x834FC, 3, b"(Landroid/os/Bundle;)V"),
            (0x83518, 2, b"readBundle"),
            (0x83520, 3, b"(Ljava/lang/ClassLoader;)Landroid/os/Bundle;"),
            (0x1BEAC8, 1, b"android/app/ContentProviderHolder"),
            (0x1BEAF4, 2, b"info"),
            (0x140FF0, 8, b"android/app/INotificationManager$Stub"),
            (0x141000, 1, b"TRANSACTION_enqueueToast"),
            (0x141014, 1, b"TRANSACTION_cancelAllNotifications"),
            (0x1412D4, 1, b"com.vdesk")):
        verify_string_load(elf, data, pc, reg, value)
    # sLastIntent gets stored through x8. A non-null value branches to
    # 0x17cbb8, otherwise the function returns zero via 0x17d198.
    for pc, words in (
            (0x17CB58, "a459fc97 e81b40f9 000100f9 000940f9 5959fc97 e81b40f9 "
                       "080140f9 080100f1 e8079f1a e8010037"),
            (0x17CBB0, "bfc31fb8 79010014"),
            (0x17CBCC, "e3031faa e31700f9 6759fc97 e81f40f9 e31740f9"),
            (0x17CBF0, "6059fc97")):
        if not data.startswith(bytes.fromhex(words), next(elf.address_offsets(pc))):
            raise ValueError(f"review receiver pending Intent condition at {pc:#x}")
    print("  receiver requires non-null sLastIntent before clearing sLastStub and sLastIntent")
    # Check CallObjectMethod followed by ExceptionClear for all three
    # lookups. Only a non-null package result skips the Application call.
    for call in (0x190414, 0x19048C, 0x1904DC):
        for pc, expected in ((call, 0xD63F0100), (call + 16, 0xF9404508), (call + 24, 0xD63F0100)):
            word, = struct.unpack_from("<I", data, next(elf.address_offsets(pc)))
            if word != expected:
                raise ValueError(f"review receiver lookup at {pc:#x}")
    for pc, words in ((0x190488, "e4031f2a"),  # mov w4, wzr
                      (0x1904AC, "a8835bf8 080100f1 e8079f1a 28020037")):
        if not data.startswith(bytes.fromhex(words), next(elf.address_offsets(pc))):
            raise ValueError(f"review receiver ApplicationInfo fallback at {pc:#x}")
    print("  Receiver package query uses zero flags and falls back on null after ExceptionClear")
    # Receiver method and field IDs pass through a second cache.
    for field, store, slot, copy, dest, use in (
            ("getPackageManager", 0x84780, 0xBE8, 0x18E750, 0xD08, 0x190410),
            ("package info lookup", 0x84CD0, 0xC58, 0x18E780, 0xD80, 0x190480),
            ("application fallback", 0x84574, 0xBD8, 0x18E75C, 0xD78, 0x1904D8),
            ("flags", 0x8491C, 0x1318, 0x18E9C0, 0xE48, 0x190740),
            ("packageName", 0x84988, 0x1330, 0x18E990, 0xE28, 0x1907A8),
            ("processName", 0x849AC, 0x1338, 0x18E9A8, 0xE38, 0x190964),
            ("theme", 0x84958, 0x1328, 0x18E9CC, 0xE50, 0x190AF0),
            ("targetActivity", 0x849EC, 0x1348, 0x18E9D8, 0xE58, 0x190B90),
            ("screenOrientation", 0x84A0C, 0x1350, 0x18E9E4, 0xCA8, 0x190C3C),
            ("configChanges", 0x84A2C, 0x1358, 0x18E9F0, 0xE60, 0x190CE4)):
        for pc, opcode, offset in ((store, 0xF9000100, slot), (copy, 0xF9400109, slot),
                                   (copy + 8, 0xF9000149, dest), (use, 0xF9400122, dest)):
            word, = struct.unpack_from("<I", data, next(elf.address_offsets(pc)))
            if word != opcode | ((offset // 8) << 10):
                raise ValueError(f"review receiver {field} cache at {pc:#x}")
        print(f"  receiver {field} cache {slot:#x} -> {dest:#x} used at {use:#x}")
    # Receiver field reads, clears and method calls all load the cached
    # JNI ID in x2. Match the store in the cache initializer to each use.
    for label, store, slot, uses in (
            ("BinderProxy", 0x818B4, 0x68, [(0x155D38, 8)]),
            ("BinderProxy.mNativeData", 0x82564, 0x11B8, [(0x155D68, 8)]),
            ("sLastStub", 0x84738, 0x14A0, [(0x17CB2C, 8), (0x17CBC8, 8)]),
            ("sLastIntent", 0x84750, 0x14A8, [(0x17CB54, 8), (0x17CBEC, 8)]),
            ("Intent copy", 0x82A08, 0x1038, [(0x17CE5C, 9)]),
            ("ComponentName", 0x82724, 0xA48, [(0x17CFA0, 8)]),
            ("setComponent", 0x8283C, 0xA88, [(0x17CFFC, 8)])):
        displacement = (slot // 8) << 10
        saved, = struct.unpack_from("<I", data, next(elf.address_offsets(store)))
        if saved != (0xF9000100 | displacement):  # str x0, [x8, #slot]
            raise ValueError(f"review {label} JNI cache store")
        for pc, base in uses:
            load, = struct.unpack_from("<I", data, next(elf.address_offsets(pc)))
            if load != (0xF9400002 | base << 5 | displacement):
                raise ValueError(f"review {label} JNI cache load at {pc:#x}")
        print(f"  JNI {label} cache {slot:#x} used at", *(hex(pc) for pc, _ in uses))
    # The token registry and the result table have different allocation
    # rules. Token positions are one-based and a free hole precedes growth.
    for pc, words in (
            (0x155988, "0a0380d2 297d0a9b 086969b8 08010071 e8079f1a c8000037 "
                       "01000014 a8c35eb8 08050011 a8c31fb8"),  # stride 24, return i + 1
            (0x155A04, "08791f53 e80700b9 04000014 08018052"),  # double or start at 8
            (0x155AA8, "e90740f9 280d40b9 08050011 280d00b9 a8c31fb8"),
            (0x155BA8, "e80b40f9 1f0900f9 e80b40f9 1f0500f9 e80b40f9 1f0100b9"),
            (0x155E44, "08050071 09038052 0829299b 080540f9 e90f40f9 080109eb "
                       "e8079f1a a8000037 01000014 e81740b9 a8c31fb8 09000014")):
        if not data.startswith(bytes.fromhex(words), next(elf.address_offsets(pc))):
            raise ValueError(f"review Activity token registry at {pc:#x}")
    print("  Activity token lookup uses one-based positions, reusing the first cleared entry")
    # NC13 and NC20 reach the same take helper. Compare the ARM64
    # operations on the eight pairs as well as the call graph below.
    for pc, words in (
            (0x157FCC, "284100b9"),  # publish owner at +0x40
            (0x157508, "084140b9 a9435fb8 0801096b e8079f1a c8000037 01000014 "
                       "e90f40f9 08008012 284100b9"),  # clear only the retiring owner
            (0x1575E0, "288540b9 08050071 288500b9"),  # compact retired requests
            (0x191A50, "e02300b9 e82340b9 08010071 e8c79f1a a8000037 "
                       "01000014 e02340b9 b8e4ff97"),  # positive index after resume
            (0x1580A4, "084140b9"),  # NC14 current owner, adjacent to pairs at +0x44
            (0x158138, "080d098b 080540b9 a9035fb8 0801096b e8079f1a 68010037 "
                       "01000014 e90340f9 a8435fb8 29110191 ea1380b9 4af17dd3 28692ab8"),
            (0x158190, "088540b9 08210071 e8a79f1a a8030037"),  # count < 8
            (0x158204, "e8008052 288500b9"),  # reset to 7 before append
            (0x157C4C, "080d098b 080540b9 a9c35eb8 0801096b e8179f1a 68000037"),
            (0x157CC8, "08796bf8 28d92af8"),  # compact whole pairs
            (0x157CE8, "288540b9 08050071 288500b9")):  # decrement count
        if not data.startswith(bytes.fromhex(words), next(elf.address_offsets(pc))):
            raise ValueError(f"review Activity request table at {pc:#x}")
    print("  Activity requests compare code at pair +4, update owner in place, remove on take")
    verify(cases[13], cases[20] - cases[13], [0x15892C])
    # NC13 wrapper passes null resultWho and the incoming Intent to
    # 0x193500. Follow its spill slot into the JNI ResultInfo constructor.
    for pc, words in (
            (0x1934D4, "e40300f9 a0835ff8 a1435fb8 e31340b9 e40f40b9 e50340f9 e2031faa"),
            (0x19352C, "a5031df8"),  # stur x5, [x29, #-0x30]
            (0x193814, "087140f9 a0035ff8 216941f9 222146f9 a3835af8 a4c35db8 a5835db8 a6035df8 00013fd6")):
        if not data.startswith(bytes.fromhex(words), next(elf.address_offsets(pc))):
            raise ValueError(f"review NC13 ResultInfo arguments at {pc:#x}")
    print("  NC13 passes null resultWho and forwards the supplied Intent to ResultInfo")
    verify(cases[14], 0xF0, [0x18AD70, 0x158C30, 0x191C54, 0x19151C])
    verify(cases[20], cases[22] - cases[20], [0x18ADB0, 0x158C30])
    verify(cases[22], cases[16] - cases[22], [0x7E0C4, 0x1981C8])
    # Ghidra reports 228 body bytes in disjoint blocks. The fallback
    # BL at 0x158bf4 lies beyond start + 228. Bound it by the next entry.
    verify(0x158B08, min(addr for addr in sizes if addr > 0x158B08) - 0x158B08,
           [0x157314, 0x156BE4, 0x1566BC])
    for start, expected in (
            (0x1A6728, [0x1A3B50, 0x1A3DC0, 0x1A3E18, 0x1A3E70]),
            (0x17CA9C, [0x931E8, 0x931E8, 0x93170, 0x93170, 0x14DE8C,
                        0x93CAC, 0x17E794, 0x197F74, 0x15BC68, 0x15BC68,
                        0x93CAC, 0x93CAC, 0x17C034]),
            # Linear code order, including the constructor-miss scheduleReceiver branch.
            (0x17C034, [0x17C560, 0x193F4C, 0x1948E0, 0x17C6C0, 0x193F4C,
                        0x94184, 0x15BF40, 0x94184, 0x156558, 0x17C84C]),
            (0x1969BC, [0x1979C4]),
            (0x1979C4, [0x194F80] * 4),
            (0x1981C8, [0x19523C, 0x1A66F8, 0x19831C, 0x1969BC, 0x16C00C]),
            # CREATE and existing-token ARGS occupy separate branches.
            (0x16C00C, [0x16C32C, 0x16C44C, 0x17BCB4, 0x16C4FC, 0x17BDB8, 0x16C57C]),
            # Two schedule calls in each body. CREATE is conditional at 0x166ae4.
            (0x15C4C4, [0x15BA80, 0x193F80, 0x193F80, 0x17BFA4]),
            (0x166AE4, [0x15BA80, 0x193F80, 0x193F80]),
            (0x17BCB4, [0x17AFE4, 0x17B564]),
            (0x17AFE4, [0x15BA80, 0x193F80, 0x17ACE4, 0x17B364]),
            (0x17BDB8, [0x17B564]),
            (0x13D118, [0x141400]),
            (0x141400, [0x14C30C, 0x14C30C, 0x13CAF8, 0x13CAF8]),
            (0x1414AC, [0x14BF50, 0x141970]),
            (0x141610, [0x14D598, 0x14BF50]),
            (0x19151C, [0x191B14, 0x191C1C, 0x190F04, 0x1910C8, 0x191290, 0x156654, 0x18AD4C]),
            (0x18EC14, [0x156654, 0x156654, 0x191290, 0x156654, 0x18AD4C]),
            (0x156654, [0x155558, 0x155C9C]),
            (0x155C9C, [0x155EA4, 0x13CABC, 0x930CC]),
            (0x1566EC, [0x155558, 0x156134]), (0x156134, [0x155940]),
            (0x156728, [0x155558, 0x155AD0]), (0x155AD0, [0x154008, 0x155BD0]),
            (0x18AD4C, [0x158600]), (0x158600, [0x156DB4, 0x157FA0]),
            (0x157FA0, [0x8CF4C, 0x157084, 0x15720C]),
            (0x15766C, [0x8CF4C, 0x1573DC, 0x8D420]),
            (0x191C54, [0x191C1C, 0x19201C, 0x190F04, 0x191290]),
            (0x1C6204, [0x1C5BD8, 0x156684, 0x18AD84, 0x1C5BD8, 0x156684, 0x18C324]),
            (0x18AD84, [0x1586C8]), (0x1586C8, [0x156DB4, 0x1580C0]),
            (0x18AD70, [0x15865C]), (0x15865C, [0x156DB4, 0x158078]),
            (0x158078, [0x8CF4C, 0x8D420]),
            (0x158C30, [0x156DB4, 0x157314, 0x15720C, 0x157610, 0x156C5C]),
            (0x15892C, [0x157A98]), (0x157A98, [0x157BF8, 0x157368, 0x1569F8]),
            (0x1569F8, [0x1934B8]), (0x1934B8, [0x193500]),
            (0x193500, [0x158B08, 0x19201C, 0x190F04, 0x191290]),
            (0x156BE4, [0x1566BC]), (0x1566BC, [0x155EE0]), (0x18ADB0, [0x15872C]),
            (0x15872C, [0x156DB4, 0x157BF8])):
        verify(start, sizes[start], expected)


def inspect_library(archive, name, exports):
    data = archive.read(f"lib/arm64-v8a/{name}.so")
    elf = ELFFile(io.BytesIO(data))
    symbol = elf.get_section_by_name(".dynsym").get_symbol_by_name(SYMBOL)[0]
    entry = symbol["st_value"]
    table, base, default = TABLES[name]
    offsets = struct.unpack_from("<23i", data, next(elf.address_offsets(table)))
    print(f"{name} nativeExc ELF {entry:#x}")
    delta = export_delta(exports, name, data, symbol) if exports else None
    cases = {}
    for op, offset in enumerate(offsets, 1):
        pc = base + offset
        if pc == default:
            continue
        cases[op] = pc
        location = f"  Ghidra {pc + delta:#x}" if delta is not None else ""
        print(f"  {op:2}  ELF {pc:#x}{location}")
    loader = elf.get_section_by_name(".dynsym").get_symbol_by_name("JNI_OnLoad")[0]
    if name == "libvhost":
        verify_calls(elf, data, loader["st_value"], loader["st_size"],
                     [0xB758C, 0xADC9C, 0x35BB4, 0xAEEA8, 0xB01B4, 0xADEFC, 0x2E408])
        allocator = elf.get_section_by_name(".dynsym").get_symbol_by_name(
            "Java_com_sanbuff_virtual_VApp_nativeAllocateActIdx")[0]
        verify_calls(elf, data, allocator["st_value"], allocator["st_size"], [0xB5BF4])
        verify_calls(elf, data, 0xB5BF4, 208, [0xB4D28])
        # ADRP/ADD x0 at the allocator call site selects the act pool.
        if not data.startswith(bytes.fromhex("c0faff90 00a82b91"), next(elf.address_offsets(0xB60D0))) or \
                not data.startswith(b"act\0", next(elf.address_offsets(0xEAEA))):
            raise ValueError("review reference activity pool selector")
        for pc in (0xB5038, 0xB5268, 0xB5608):
            # Each iteration compares with ten and uses a 0xdc0 byte stride.
            for addr, word in ((pc, 0x71002908), (pc + 0x18, 0xD281B80A)):
                if struct.unpack_from("<I", data, next(elf.address_offsets(addr)))[0] != word:
                    raise ValueError(f"review activity pool traversal at {addr:#x}")
        print("  libvhost nativeAllocateActIdx selects act, 10 records of 0xdc0 bytes")
    else:
        verify_calls(elf, data, loader["st_value"], loader["st_size"],
                     [0x150DC0, 0x150E80, 0x150DC0, 0x150D8C, 0x14E378, 0x7C9FC, 0x150F90])
    # These rows identify transactions. A zero slot in the file cannot
    # establish whether the runtime installs a handler later.
    reloc = {r["r_offset"]: r["r_addend"]
             for r in elf.get_section_by_name(".rela.dyn").iter_relocations()}
    rows = [(0x254058 if name == "libnative" else 0xCCC68, "getIntentSender")]
    if name == "libvhost":
        rows.append((0xCC7C8, "finishReceiver"))
    for row, operation in rows:
        for slot, value in ((row, b"android/app/IActivityManager$Stub"),
                            (row + 8, b"TRANSACTION_" + operation.encode("ascii"))):
            if slot not in reloc or not data.startswith(value + b"\0", next(elf.address_offsets(reloc[slot]))):
                raise ValueError(f"review {name} {operation} entry at {slot:#x}")
        slot = row + 0x18
        if slot in reloc or struct.unpack_from("<Q", data, next(elf.address_offsets(slot)))[0] != 0:
            raise ValueError(f"review {name} {operation} handler slot")
        print(f"  {name} {operation} row at {row:#x} has zero unrelocated +0x18 slot")
    if name == "libnative" and exports:
        inspect_framework_calls(exports, elf, data, delta, cases)
    return set(cases)


def check_dispatch(branches):
    """Check the source inventory only. Runtime behavior needs a device probe."""
    src = Path(__file__).resolve().parents[2] / "src"
    cpp = (src / "launcher/platform/android/engine_port/native_exc.cpp").read_text(encoding="utf8")
    java = (src / "android_app/java/com/sanbuff/virtual/VApp.java").read_text(encoding="utf8")
    dispatch = cpp.split("Java_com_sanbuff_virtual_VApp_nativeExc(", 1)[1]
    if dispatch.count("switch (code)") != 1:
        raise ValueError("expected one nativeExc command switch")
    body = dispatch.split("switch (code) {", 1)[1]
    cases, tail = body.split("default: return nullptr;", 1)
    if tail.split() != ["}", "}"]:
        raise ValueError("unexpected nativeExc default behavior")
    actual = []
    scope = "shared"
    for line in cases.strip().splitlines():
        line = line.strip()
        if line == "#ifndef XRDROID_VHOST" and scope == "shared":
            scope = "stub"
            continue
        if line == "#endif" and scope == "stub":
            scope = "shared"
            continue
        pattern = r"case (\d+): return "
        if scope == "stub":
            pattern += r"worker \? "
        pattern += r"dispatch_(\w+)\(env, a, b, c\)"
        pattern += " : nullptr;" if scope == "stub" else ";"
        entry = re.fullmatch(pattern, line)
        if not entry:
            raise ValueError(f"unrecognized nativeExc case: {line}")
        actual.append((int(entry[1]), scope, entry[2]))
    if scope != "shared":
        raise ValueError("unterminated worker guard")
    constants = re.findall(r"public static final int NC_(\w+)\s*=\s*(\d+);", java)
    native, host = branches["libnative"], branches["libvhost"]
    if not host <= native:
        raise ValueError(f"unmapped host-only operations: {sorted(host - native)}")
    expected = [(int(code), "shared" if int(code) in host else "stub", name.lower())
                for name, code in constants]
    if sorted(code for code, _, _ in expected) != sorted(native):
        raise ValueError(f"VApp constants differ from libnative: {constants}, {sorted(native)}")
    if sorted(actual) != sorted(expected):
        raise ValueError(f"dispatch mismatch: expected {sorted(expected)}, got {sorted(actual)}")
    print(f"dispatch inventory matches: {len(native)} native, {len(host)} shared")


def compare_path_calls(reference, candidate):
    """Read ARM64 number/name pairs in both APKs, including RELR in-place addends."""
    def read(path):
        with ZipFile(path) as archive:
            return ELFFile(io.BytesIO(archive.read("lib/arm64-v8a/libnative.so")))

    def rows(elf, start):
        reloc = {r["r_offset"]: r["r_addend"]
                 for r in elf.get_section_by_name(".rela.dyn").iter_relocations()
                 if r["r_info_type"] == 1027}
        result = []
        elf.stream.seek(next(elf.address_offsets(start)))
        table = elf.stream.read(17 * 16)
        for i in range(0, len(table), 16):
            nr, pointer = struct.unpack_from("<I4xQ", table, i)
            address = reloc.get(start + i + 8, pointer)
            elf.stream.seek(next(elf.address_offsets(address)))
            name = elf.stream.read(64).split(bytes(1), 1)[0].decode("ascii")
            result.append((nr, name))
        return result

    expected = rows(read(reference), 0x24E8D8)
    elf = read(candidate)
    def matching_tables(image):
        section = image.get_section_by_name(".data.rel.ro")
        data = section.data()
        return [section["sh_addr"] + i for i in range(0, len(data) - 16 * len(expected) + 1, 8)
                if all(struct.unpack_from("<I", data, i + 16 * j)[0] == nr
                       for j, (nr, _) in enumerate(expected))]

    for path in (reference, candidate):
        with ZipFile(path) as archive:
            host = ELFFile(io.BytesIO(archive.read("lib/arm64-v8a/libvhost.so")))
        if matching_tables(host):
            raise ValueError(f"worker syscall table present in {path.name} libvhost")
    offsets = matching_tables(elf)
    if len(offsets) != 1:
        raise ValueError(f"expected one matching ARM64 syscall table, got {len(offsets)}")
    actual = rows(elf, offsets[0])
    if actual != expected:
        raise ValueError(f"syscall name mismatch: {actual} vs {expected}")
    print("ARM64 path/stat table matches:", " ".join(f"{nr}/{name}" for nr, name in actual))


def check_engine_exports(path):
    """Verify the APK itself, including the ordered reply used by the host."""
    replies = {"Java_com_xrdroid_venture_XrStubContext_deliverOrderedResult",
               "Java_com_xrdroid_venture_XrRuntime_orderedDispatcher",
               "Java_com_xrdroid_venture_XrRuntime_scopeReceiver",
               "Java_com_xrdroid_venture_XrRuntime_receiveRegistered",
               "Java_com_xrdroid_venture_XrRuntime_relayDispatcher"}
    binding = "Java_com_sanbuff_stub_StubService_beginBinding"
    with ZipFile(path) as archive:
        # Earlier APKs also carried a DEX array inside the native engines.
        # Checking only classes.dex misses dormant Instrumentation overrides.
        retired = (b"consumePoolStop", b"postPoolStop", b"debug.vdesk.preload", b"prepareArtNative", b"restrictProcess", b"configureGuest\x00",
                   b"com.sanbuff.renderer.IWebViewRenderer",
                   b"Lcom/sanbuff/stub/StubReceiverBase$Delivery;",
                   b"Lcom/sanbuff/stub/StubReceiverBase$DeliveryIntent;",
                   b"Java_com_sanbuff_stub_StubReceiverBase_deliverGuest",
                   b"Lcom/sanbuff/stub/HostInstrumentation;",
                   b"Lcom/sanbuff/stub/HostActivityClientProxy;",
                   b"Lcom/sanbuff/stub/HostWindowCallbackProxy;",
                   b"Lcom/xrdroid/venture/XrActivityInstrumentation;")
        for name in archive.namelist():
            if not name.endswith((".dex", "/libnative.so", "/libvhost.so", "/libventure.so")):
                continue
            blob = archive.read(name)
            for descriptor in retired:
                if descriptor in blob:
                    raise ValueError(f"{name} contains retired adapter {descriptor!r}")
        print("No retired launch or window adapters in DEX or engine libraries")
        for lib in ("venture", "native", "vhost"):
            data = archive.read(f"lib/arm64-v8a/lib{lib}.so")
            elf = ELFFile(io.BytesIO(data))
            names = {s.name for s in elf.get_section_by_name(".dynsym").iter_symbols()
                     if s["st_shndx"] != "SHN_UNDEF"}
            required = {"SDL_main"} if lib == "venture" else {SYMBOL, "JNI_OnLoad", *replies}
            package_api = {f"Java_com_xrdroid_venture_XrArchivePackages_{entry}"
                           for entry in ("registerQueries", "newEndpoint", "owner", "onTransact")}
            if lib == "native":
                required.add(binding)
                required.update(package_api)
                imports = {s.name for s in elf.get_section_by_name(".dynsym").iter_symbols()
                           if s["st_shndx"] == "SHN_UNDEF"}
                binder = {"AIBinder_fromJavaBinder", "AIBinder_toJavaBinder",
                          "AIBinder_incStrong", "AIBinder_decStrong", "AIBinder_Class_define",
                          "AIBinder_new", "AIBinder_getUserData", "AIBinder_getClass"}
                if binder - imports:
                    raise ValueError(f"missing NDK Binder imports: {binder - imports}")
                print("libnative.so: NDK Binder conversions and strong reference imports present")
            forbidden = {SYMBOL, *replies} if lib == "venture" else {"SDL_main"}
            forbidden.update({"Java_com_xrdroid_venture_XrRuntime_initEngineNative",
                              "Java_com_xrdroid_venture_XrRuntime_prepareFrameworkCacheNative"})
            if lib != "native":
                forbidden.update(package_api)
                forbidden.update(n for n in names if n.startswith("Java_com_sanbuff_stub_"))
            if required - names or forbidden & names:
                raise ValueError(f"lib{lib} missing {required - names}, unexpected {forbidden & names}")
            deps = {tag.needed for tag in elf.get_section_by_name(".dynamic").iter_tags("DT_NEEDED")}
            if deps & {"libnative.so", "libvhost.so"}:
                raise ValueError(f"lib{lib} links a process-specific engine unconditionally")
            print(f"lib{lib}.so: verified role exports and engine dependencies")


def check_service_start(method):
    instructions = list(method.get_instructions())
    calls = [ins.get_output() for ins in instructions if ins.get_name().startswith("invoke")]
    forbidden = ("Landroid/os/Handler;->post", "Landroid/content/Intent;->get",
                 "Lcom/sanbuff/stub/StubService;->onStartCommand(")
    if any(marker in call for marker in forbidden for call in calls):
        raise ValueError("StubService start requeues or reads the envelope before dispatch")
    if sum("Lcom/sanbuff/virtual/VApp;->nativeExc(" in call for call in calls) != 1:
        raise ValueError("expected one nativeExc call site in StubService.onStartCommand")

    # Both audited DEX files use this straight-line suffix. Match registers
    # relative to p0 because D8 can allocate different numbers of locals.
    code = method.get_code()
    p0 = code.get_registers_size() - code.get_ins_size()
    pos = next(i for i, ins in enumerate(instructions)
               if "Lcom/sanbuff/virtual/VApp;->nativeExc(" in ins.get_output())
    if pos < 3 or code.get_ins_size() != 4:
        raise ValueError("unexpected service callback signature or argument setup")
    box, result, literal, invoke = instructions[pos - 3:pos + 1]
    if not (box.get_output().startswith(f"v{p0 + 3}, Ljava/lang/Integer;->valueOf(I)")
            and result.get_name() == "move-result-object"
            and literal.get_name().startswith("const/")):
        raise ValueError("review service startId boxing in DEX")
    op, value = literal.get_output().split(", ")
    args = f"{op}, v{p0}, v{p0 + 1}, {result.get_output()}, "
    if value != "22" or not invoke.get_output().startswith(args):
        raise ValueError("expected nativeExc(22, this, intent, boxedStartId)")
    print("  verified StubService DEX argument sequence", args.rstrip(", "))


ACTIVITY = "Lcom/sanbuff/stub/StubActivity"
ACTIVITY_EDGES = {
    (ACTIVITY + ";", "onActivityResult"): "StubActivity;->nativeStubActivityResult(",
    (ACTIVITY + ";", "nativeStubActivityResult"): "VApp;->nativeExc(",
    (ACTIVITY + ";", "nativeStubLifecycle"): "VApp;->nativeExc(",
    (ACTIVITY + ";", "onRequestPermissionsResult"): "View;->post(",
    (ACTIVITY + "$PermResultPost;", "<init>"): "return-void",
    (ACTIVITY + "$PermResultPost;", "run"): "VApp;->nativeExc(",
}


def argument_trace(method, stop):
    """Normalize straight-line DEX setup through the selected call, including reused p registers."""
    code = method.get_code()
    first = code.get_registers_size() - code.get_ins_size()
    registers = {f"v{first+i}": f"p{i}" for i in range(code.get_ins_size())}
    trace = [method.get_descriptor()]
    for ins in method.get_instructions():
        op, text = ins.get_name(), ins.get_output()
        fields = text.split(", ")
        if op.startswith("invoke-"):
            trace.append((op, fields[-1], *(registers[r] for r in fields[:-1])))
        elif op == "move-result-object":
            registers[fields[0]] = ("result", len(trace) - 1)
        elif op.startswith("const/") or op == "new-instance":
            registers[fields[0]] = fields[1]
        elif op in ("iget", "iget-object"):
            registers[fields[0]] = (registers[fields[1]], fields[2])
        elif op in ("iput", "iput-object"):
            trace.append((op, fields[2], registers[fields[0]], registers[fields[1]]))
        elif op != "return-void":
            raise ValueError(f"review {method.get_name()} DEX before {stop}: {op} {text}")
        if stop == op or (op.startswith("invoke-") and stop in fields[-1]):
            return trace
    raise ValueError(f"{method.get_name()} missing {stop}")


DIRECT_EDGES = {
    ("Lcom/sanbuff/stub/WebViewRendererStub;", "onBind"): (16,),
    ("Lcom/vdesk/DeviceProfileEditActivity;", "onCreate"): (17, 19),
    ("Lcom/sanbuff/virtual/fingerprint/WebFpInjector;", "scriptFor"): (18,),
    ("Lcom/vdesk/ChromiumSslDb;", "locateNative"): (23,),
}


def direct_command(previous, invoke):
    """Trace the command literal through D8's profile key construction."""
    register = invoke.get_output().split(", ")[0]
    for instruction in reversed(previous):
        match = re.fullmatch(r"const/(?:4|16) (v[0-9]+), (-?[0-9]+)", instruction)
        if match:
            if match[1] == register:
                return int(match[2])
            continue
        # D8 hoists NC17 above the loop exit. Follow only the fallthrough
        # and stop on unknown instructions or any write to the command.
        if re.fullmatch(r"if-ge v\d+, v\d+, \+[0-9a-f]+h", instruction):
            continue
        if instruction.startswith(("invoke-direct ", "invoke-virtual ")) and \
                "Ljava/lang/StringBuilder;->" in instruction:
            continue
        write = re.match(r"(?:new-instance|const-string|move-result-object) (v\d+)\b", instruction)
        if not write or write[1] == register:
            break
    raise ValueError(f"review command register {register} at {invoke.get_output()}")


def app_init_prefix(method, strict):
    """Check the diagnostic exception boundary independently of register allocation."""
    if strict and "final" not in method.get_access_flags_string().split():
        raise ValueError("VApp.onCreate must be final")
    regions = method.get_code().get_tries()
    if strict and len(regions) != 1:
        raise ValueError("review VApp.onCreate exception regions")
    # DEX try_item offsets are in 16-bit code units, Androguard indices in bytes.
    start = end = 0
    if strict:
        start = 2 * regions[0].get_start_addr()
        end = start + 2 * regions[0].get_insn_count()
    protected = []
    prefix = []
    for offset, ins in method.get_instructions_idx():
        if not ins.get_name().startswith("invoke-"):
            continue
        target = ins.get_output().split(", ")[-1].split("(")[0]
        if start <= offset < end:
            protected.append(target)
        if target == "Lcom/sanbuff/virtual/VApp;->nativeExc":
            context = "Lcom/sanbuff/virtual/VApp;->getApplicationContext"
            if strict and protected != [context, "Lcom/sanbuff/virtual/DiagCrash;->install",
                             context, "Lcom/sanbuff/virtual/DiagWatchdog;->start"]:
                raise ValueError(f"unexpected protected startup calls: {protected}")
            return prefix
        if target.startswith("Lcom/"):
            prefix.append(target)
    raise ValueError("VApp.onCreate missing nativeExc")


def receiver_publication(method, reference):
    owner = "Lcom/sanbuff/stub/StubReceiverBase;"
    body = [(ins.get_name(), ins.get_output()) for ins in method.get_instructions()]
    if reference:
        # In the 1.6 DEX v0 is this, v1 is Context and v2 is the Intent.
        expected = [("sput-object", f"v0, {owner}->sLastStub {owner}"),
                    ("sput-object", f"v2, {owner}->sLastIntent Landroid/content/Intent;"),
                    ("return-void", "")]
        if body != expected:
            raise ValueError(f"review original StubReceiverBase.onReceive: {body}")
        return "publishes stub and Intent then returns"
    # Candidate instruction order only. Device tests exercise ownership
    # and replay rather than inferring runtime behavior from this inventory.
    writes = [(i, arg) for i, (op, arg) in enumerate(body)
              if op == "sput-object" and owner + "->sLast" in arg]
    if (len(writes) != 2 or "->sLastStub " not in writes[0][1]
            or "->sLastIntent " not in writes[1][1]
            or any("->claimReceiver(" in arg for _, arg in body)):
        raise ValueError("review candidate receiver publication")
    return "publishes stub and Intent without claiming inside onReceive"



def show_calls(path, reference=False, strict=False):
    from loguru import logger
    logger.disable("androguard")
    from androguard.core.dex import DEX

    # Show the actual invoke and preceding instructions. Nearby constants
    # alone do not establish the argument value across control-flow joins.
    publication = None
    checked_start = checked_bind = False
    binding_endpoint = False
    package_endpoint = False
    activity = {}
    launch_writes = []
    prefix = None
    callers = Counter()
    commands = {}
    with ZipFile(path) as archive:
        for name in archive.namelist():
            if not (name.startswith("classes") and name.endswith(".dex")):
                continue
            for cls in DEX(archive.read(name)).get_classes():
                if not reference and cls.get_name() == "Lcom/xrdroid/venture/XrStubContext;":
                    if any(m.get_name() in {"bindService", "bindIsolatedService", "bindServiceInstance",
                                             "unbindService"} for m in cls.get_methods()):
                        raise ValueError("guest Context overrides binding")
                if not reference and cls.get_name() == "Lcom/xrdroid/venture/XrBindingEndpoint;":
                    raise ValueError("legacy Java binding endpoint remains")
                if not reference and cls.get_name() == "Lcom/xrdroid/venture/XrActivityManager;":
                    native = {m.get_name() for m in cls.get_methods() if m.get_access_flags() & 0x100}
                    names = {m.get_name() for m in cls.get_methods()}
                    binding_endpoint = ("activate" in names
                                        and "dispatchParcel" in names
                                        and "install" not in names
                                        and "createEndpoint" not in native
                                        and "clearEndpoint" not in native
                                        and "Ljava/lang/reflect/Proxy;" not in
                                        {i.get_output() for m in cls.get_methods()
                                         for i in m.get_instructions()})
                if not reference and cls.get_name() in {"Lcom/xrdroid/venture/XrStubRoutes;",
                                                        "Lcom/xrdroid/venture/XrServiceConnection;"}:
                    removed = {"bindFramework", "bindLocal", "reserveLocal", "dispatchLocal", "bindingInfo",
                               "doBind", "isLocalService"}
                    if any(m.get_name() in removed for m in cls.get_methods()):
                        raise ValueError("legacy guest binding path remains")
                if not reference and cls.get_name() == "Lcom/xrdroid/venture/XrArchivePackages;":
                    if ("Ljava/lang/reflect/InvocationHandler;" in cls.get_interfaces()
                            or cls.get_superclassname() != "Landroid/os/Binder;"):
                        raise ValueError("unexpected archive package endpoint")
                    methods = {m.get_name(): m for m in cls.get_methods()}
                    if not all(methods[n].get_access_flags() & 0x100 for n in
                               ("registerQueries", "newEndpoint", "owner", "onTransact")):
                        raise ValueError("archive package transport is not native")
                    calls = [i.get_output() for m in cls.get_methods() for i in m.get_instructions()]
                    if any("Ljava/lang/reflect/Proxy;" in i for i in calls):
                        raise ValueError("archive package proxy remains in DEX")
                    package_endpoint = any("->newEndpoint()" in i for i in calls)
                for method in cls.get_methods():
                    edge = cls.get_name(), method.get_name()
                    if edge == ("Lcom/sanbuff/stub/StubReceiverBase;", "onReceive"):
                        if publication is not None:
                            raise ValueError(f"{path} ambiguous StubReceiverBase.onReceive")
                        publication = receiver_publication(method, reference)
                    if edge == ("Lcom/sanbuff/virtual/VApp;", "onCreate"):
                        prefix = app_init_prefix(method, strict)
                    if edge in ACTIVITY_EDGES:
                        if edge in activity:
                            raise ValueError(f"ambiguous Activity entry {edge}")
                        activity[edge] = argument_trace(method, ACTIVITY_EDGES[edge])
                    if (cls.get_name() == "Lcom/sanbuff/stub/StubService;"
                            and method.get_name() == "onStartCommand"):
                        check_service_start(method)
                        checked_start = True
                    if (cls.get_name() == "Lcom/sanbuff/stub/StubService;"
                            and method.get_name() == "onBind"):
                        body = [(ins.get_name(), ins.get_output()) for ins in method.get_instructions()]
                        if (len(body) != 2 or body[0][0] != "const/4" or body[1][0] != "return-object"
                                or body[0][1] != body[1][1] + ", 0"):
                            raise ValueError(f"unexpected {path.name} onBind: {body}")
                        print(path.name, "StubService.onBind returns null directly")
                        checked_bind = True
                    previous = deque(maxlen=12)
                    for ins in method.get_instructions():
                        text = ins.get_name() + " " + ins.get_output()
                        if text.startswith("sput-object ") and ACTIVITY + ";->" in text:
                            for field in ("sLaunchIntent", "sInstance"):
                                if ACTIVITY + ";->" + field + " " in text:
                                    launch_writes.append((edge, field))
                        if text.startswith("invoke") and "VApp;->nativeExc(" in text:
                            callers[edge] += 1
                            if edge in DIRECT_EDGES:
                                commands.setdefault(edge, []).append(direct_command(previous, ins))
                            print(path.name, name, cls.get_name(), method.get_name())
                            print(*previous, text, sep="\n    ")
                        previous.append(text)
    expected = [((ACTIVITY + ";", "onCreate"), field) for field in ("sLaunchIntent", "sInstance")]
    if not reference:
        # XRDroid releases the last pair when its owning window is destroyed.
        expected += [((ACTIVITY + ";", "onDestroy"), field) for field in ("sInstance", "sLaunchIntent")]
    if launch_writes != expected:
        raise ValueError(f"{path} unexpected Activity launch publications {launch_writes}")
    print(path.name, "StubActivity launch field writes", launch_writes)
    if not reference and not binding_endpoint:
        raise ValueError("missing native IAM endpoint / binding transport")
    if not reference and not package_endpoint:
        raise ValueError("missing native archive package endpoint call")
    if not publication:
        raise ValueError(f"{path} missing StubReceiverBase.onReceive")
    print(path.name, "StubReceiverBase.onReceive", publication)
    if not checked_bind:
        raise ValueError(f"{path} StubService.onBind missing")
    if not checked_start:
        raise ValueError(f"{path} has no StubService.onStartCommand")
    if not prefix or "Lcom/sanbuff/virtual/VApp;->nativePrepareDirs" not in prefix:
        raise ValueError(f"{path} missing VApp.nativePrepareDirs before NC1")
    print(path.name, "DEX calls before NC1 (includes conditional sites):", *prefix)
    return activity, callers, commands, prefix


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path)
    parser.add_argument("--exports", type=Path, help="sanbuff-cpp checkout")
    parser.add_argument("--check-dispatch", action="store_true",
                        help="compare both ELF tables to local C++ entries and Java constants")
    parser.add_argument("--calls", action="store_true", help="print DEX call sites")
    parser.add_argument("--candidate", type=Path, help="also print this APK's DEX calls")
    parser.add_argument("--candidate-symbols", type=Path,
                        help="check APK bootstrap sites with matching unstripped engine libraries")
    args = parser.parse_args()
    if args.candidate_symbols:
        if not args.candidate:
            parser.error("--candidate-symbols requires --candidate")
        with ZipFile(args.candidate) as archive:
            for library in ("libnative.so", "libvhost.so"):
                check_bootstrap(archive, args.candidate_symbols, library)
    if hashlib.sha256(args.reference.read_bytes()).hexdigest() != REFERENCE_SHA256:
        parser.error("reference SHA-256 mismatch, cannot use version-specific jump tables")
    with ZipFile(args.reference) as archive:
        branches = {name: inspect_library(archive, name, args.exports) for name in TABLES}
    if args.check_dispatch:
        check_dispatch(branches)
        if args.candidate:
            check_engine_exports(args.candidate)
            compare_path_calls(args.reference, args.candidate)
    if args.calls or args.candidate:
        reference, original, ref_commands, ref_prefix = show_calls(
            args.reference, reference=True, strict=args.check_dispatch)
    if args.candidate:
        candidate, current, commands, prefix = show_calls(
            args.candidate, strict=args.check_dispatch)
        for label, sites in (("reference-only", Counter(ref_prefix) - Counter(prefix)),
                             ("candidate-only", Counter(prefix) - Counter(ref_prefix))):
            for site, count in sites.items():
                print(f"  before NC1 {label} {count}x {site}")
        print(f"Direct nativeExc calls: reference {sum(original.values())}, candidate {sum(current.values())}")
        for label, difference in (("reference-only", original - current), ("candidate-only", current - original)):
            for (owner, method), count in sorted(difference.items()):
                print(f"  {label} {count}x {owner} {method}")
        if args.check_dispatch:
            if ref_prefix != prefix:
                raise ValueError(f"VApp calls before NC1 differ: {ref_prefix} vs {prefix}")
            if original != current:
                raise ValueError("direct nativeExc caller inventory differs")
            for edge, expected in DIRECT_EDGES.items():
                if ref_commands.get(edge) != list(expected) or commands.get(edge) != list(expected):
                    raise ValueError(f"unexpected nativeExc commands for {edge}: "
                                     f"{ref_commands.get(edge)} vs {commands.get(edge)}")
            print("Direct command registers match: 16, 17, 18, 19, 23")
            for edge in ACTIVITY_EDGES:
                if edge not in reference or reference[edge] != candidate.get(edge):
                    raise ValueError(f"DEX argument mismatch {edge}: "
                                     f"{reference.get(edge)} vs {candidate.get(edge)}")
            print("Activity DEX argument traces match: 13, 14, 20 including permission post")


if __name__ == "__main__":
    main()
