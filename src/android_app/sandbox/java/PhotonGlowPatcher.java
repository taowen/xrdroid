// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.util.Log;
import java.nio.charset.StandardCharsets;
import java.util.zip.CRC32;

/**
 * Ported from arctrl OvrPlatformHook.cpp (fixGlowBufferLifetime, commits 46c03f41a + eafa5c9bc).
 * Certain ARM64 Photon libvulkansurface.so builds call AHardwareBuffer_acquire a second time in
 * SendHardwareBufferToNative without a matching release; Java already retains the frame through
 * the native release callback. Patches the extracted read-only copy on disk instead of using
 * runtime hooks or mprotect.
 */
final class PhotonGlowPatcher {
    private PhotonGlowPatcher() {}

    static final String LIBRARY_NAME = "libvulkansurface.so";
    static final int MAX_BYTES = 8 * 1024 * 1024;
    private static final int BUILD_ID_OFFSET = 0x318;
    private static final int ARM64_NOP = 0xd503201f;

    private static final class GlowBuild {
        final byte[] buildId;
        final long acquireVa;
        final int acquireOp;

        GlowBuild(byte[] buildId, long acquireVa, int acquireOp) {
            this.buildId = buildId;
            this.acquireVa = acquireVa;
            this.acquireOp = acquireOp;
        }
    }

    private static final class GlowMatch {
        final int fileOffset;
        final int acquireOp;
        final String method;

        GlowMatch(int fileOffset, int acquireOp, String method) {
            this.fileOffset = fileOffset;
            this.acquireOp = acquireOp;
            this.method = method;
        }
    }

    private static final class GlowElfInfo {
        final int funcFileOffset;
        final long funcVa;
        final int funcSize;
        final long fromPltVa;
        final long acquirePltVa;

        GlowElfInfo(int funcFileOffset, long funcVa, int funcSize, long fromPltVa, long acquirePltVa) {
            this.funcFileOffset = funcFileOffset;
            this.funcVa = funcVa;
            this.funcSize = funcSize;
            this.fromPltVa = fromPltVa;
            this.acquirePltVa = acquirePltVa;
        }
    }

    private static final GlowBuild[] KNOWN_BUILDS = new GlowBuild[]{
            new GlowBuild(new byte[]{
                    (byte) 0x3a, (byte) 0x59, (byte) 0xb4, (byte) 0x87, (byte) 0xaf,
                    (byte) 0xee, (byte) 0x10, (byte) 0xaa, (byte) 0x2f, (byte) 0xa2,
                    (byte) 0x68, (byte) 0x31, (byte) 0x45, (byte) 0x07, (byte) 0x51,
                    (byte) 0x2b, (byte) 0x5f, (byte) 0x07, (byte) 0x8d, (byte) 0x0e
            }, 0x200c0L + 0x48L, 0x94009886),
            new GlowBuild(new byte[]{
                    (byte) 0x43, (byte) 0x17, (byte) 0xe3, (byte) 0x87, (byte) 0x43,
                    (byte) 0xe7, (byte) 0xc0, (byte) 0x50, (byte) 0x81, (byte) 0x08,
                    (byte) 0x5e, (byte) 0x08, (byte) 0xa4, (byte) 0xd6, (byte) 0x86,
                    (byte) 0x25, (byte) 0x33, (byte) 0xcb, (byte) 0x3e, (byte) 0x61
            }, 0x1ffecL + 0x48L, 0x9400987b),
    };

    private static int readU16Le(byte[] b, int off) {
        return (b[off] & 0xff) | ((b[off + 1] & 0xff) << 8);
    }

    private static int readU32Le(byte[] b, int off) {
        return (b[off] & 0xff)
                | ((b[off + 1] & 0xff) << 8)
                | ((b[off + 2] & 0xff) << 16)
                | ((b[off + 3] & 0xff) << 24);
    }

    private static long readU64Le(byte[] b, int off) {
        return (readU32Le(b, off) & 0xffffffffL)
                | ((readU32Le(b, off + 4) & 0xffffffffL) << 32);
    }

    private static void writeU32Le(byte[] b, int off, int value) {
        b[off] = (byte) (value & 0xff);
        b[off + 1] = (byte) ((value >>> 8) & 0xff);
        b[off + 2] = (byte) ((value >>> 16) & 0xff);
        b[off + 3] = (byte) ((value >>> 24) & 0xff);
    }

    private static boolean isArm64ElfBytes(byte[] elf) {
        return elf.length >= 64
                && elf[0] == 127 && elf[1] == 'E' && elf[2] == 'L' && elf[3] == 'F'
                && elf[4] == 2 && elf[5] == 1
                && readU16Le(elf, 18) == 183;
    }

    private static boolean checkRange(byte[] elf, long off, long size) {
        return off >= 0 && size >= 0 && off <= elf.length && size <= elf.length - off;
    }

    private static int elf64VaToFileOffset(byte[] elf, long va) {
        if (!isArm64ElfBytes(elf)) return -1;
        long phoff = readU64Le(elf, 32);
        int phentsize = readU16Le(elf, 54);
        int phnum = readU16Le(elf, 56);
        if (phoff < 0 || phentsize < 56 || phnum <= 0) return -1;
        for (int i = 0; i < phnum; ++i) {
            long entryOff = phoff + (long) i * phentsize;
            if (entryOff < 0 || entryOff + 56 > elf.length) return -1;
            int off = (int) entryOff;
            if (readU32Le(elf, off) != 1) continue; // PT_LOAD
            long pOffset = readU64Le(elf, off + 8);
            long pVaddr = readU64Le(elf, off + 16);
            long pFilesz = readU64Le(elf, off + 32);
            if (va >= pVaddr && pFilesz >= 4 && va - pVaddr <= pFilesz - 4) {
                long fileOff = pOffset + (va - pVaddr);
                if (fileOff >= 0 && fileOff + 4 <= elf.length) return (int) fileOff;
            }
        }
        return -1;
    }

    private static String readCString(byte[] elf, long strOff, long strSize, long nameOff) {
        if (nameOff < 0 || nameOff >= strSize) return null;
        long start = strOff + nameOff;
        long end = strOff + strSize;
        if (start < 0 || end > elf.length) return null;
        int cur = (int) start;
        int limit = (int) end;
        while (cur < limit && elf[cur] != 0) ++cur;
        return new String(elf, (int) start, cur - (int) start, StandardCharsets.UTF_8);
    }

    private static long decodeArm64AdrpPage(long pc, int op) {
        int immlo = (op >>> 29) & 0x3;
        int immhi = (op >>> 5) & 0x7ffff;
        int imm21 = ((immhi << 2) | immlo);
        int signedImm21 = (imm21 << 11) >> 11;
        return (pc & ~0xfffL) + ((long) signedImm21 << 12);
    }

    private static long decodeArm64BlTarget(long pc, int op) {
        int imm26 = op & 0x03ffffff;
        int signedImm26 = (imm26 << 6) >> 6;
        return pc + ((long) signedImm26 << 2);
    }

    private static int encodeArm64Bl(long fromVa, long targetVa) {
        long delta = targetVa - fromVa;
        if ((delta & 3L) != 0 || delta < -(1L << 27) || delta >= (1L << 27)) return 0;
        return 0x94000000 | (int) ((delta >> 2) & 0x03ffffffL);
    }

    // Dynamic ELF64 (.dynsym + .dynstr + .rela.plt + .plt) analyzer for future
    // Photon libvulkansurface.so builds. Refuses to patch if AHardwareBuffer_release
    // is imported (indicating upstream fixed the lifetime mismatch).
    private static GlowElfInfo analyzeElf(byte[] elf) {
        if (!isArm64ElfBytes(elf)) return null;
        long shoff = readU64Le(elf, 40);
        int shentsize = readU16Le(elf, 58);
        int shnum = readU16Le(elf, 60);
        int shstrndx = readU16Le(elf, 62);
        if (shoff <= 0 || shentsize < 64 || shnum <= 0 || shnum > 4096) return null;
        if (!checkRange(elf, shoff, (long) shentsize * shnum)) return null;

        long shstrOff = 0, shstrSize = 0;
        if (shstrndx > 0 && shstrndx < shnum) {
            int ss = (int) (shoff + (long) shstrndx * shentsize);
            shstrOff = readU64Le(elf, ss + 24);
            shstrSize = readU64Le(elf, ss + 32);
            if (!checkRange(elf, shstrOff, shstrSize)) shstrSize = 0;
        }

        long dynsymOff = 0, dynsymSize = 0, dynsymEnt = 0;
        int dynsymLink = -1;
        long pltOff = 0, pltVa = 0, pltSize = 0;
        for (int i = 0; i < shnum; ++i) {
            int sh = (int) (shoff + (long) i * shentsize);
            int type = readU32Le(elf, sh + 4);
            if (type == 11) { // SHT_DYNSYM
                dynsymOff = readU64Le(elf, sh + 24);
                dynsymSize = readU64Le(elf, sh + 32);
                dynsymLink = readU32Le(elf, sh + 40);
                dynsymEnt = readU64Le(elf, sh + 56);
            } else if (type == 1 && shstrSize > 0) { // SHT_PROGBITS
                String sname = readCString(elf, shstrOff, shstrSize, readU32Le(elf, sh) & 0xffffffffL);
                if (".plt".equals(sname)) {
                    pltVa = readU64Le(elf, sh + 16);
                    pltOff = readU64Le(elf, sh + 24);
                    pltSize = readU64Le(elf, sh + 32);
                }
            }
        }
        if (dynsymLink <= 0 || dynsymLink >= shnum || dynsymEnt < 24 || dynsymSize < dynsymEnt) return null;
        if (!checkRange(elf, dynsymOff, dynsymSize)) return null;
        int dynstrSh = (int) (shoff + (long) dynsymLink * shentsize);
        long dynstrOff = readU64Le(elf, dynstrSh + 24);
        long dynstrSize = readU64Le(elf, dynstrSh + 32);
        if (!checkRange(elf, dynstrOff, dynstrSize)) return null;

        long sendFuncVa = 0, sendFuncSize = 0;
        int fromSymIdx = -1, acquireSymIdx = -1;
        int symCount = (int) (dynsymSize / dynsymEnt);
        for (int i = 1; i < symCount; ++i) {
            int symOff = (int) (dynsymOff + (long) i * dynsymEnt);
            String name = readCString(elf, dynstrOff, dynstrSize, readU32Le(elf, symOff) & 0xffffffffL);
            if (name == null) continue;
            if ("AHardwareBuffer_release".equals(name)) {
                return null;
            } else if ("Java_com_interdime_myplayer_PlayerAPI_SendHardwareBufferToNative".equals(name)) {
                sendFuncVa = readU64Le(elf, symOff + 8);
                sendFuncSize = readU64Le(elf, symOff + 16);
            } else if ("AHardwareBuffer_fromHardwareBuffer".equals(name)) {
                fromSymIdx = i;
            } else if ("AHardwareBuffer_acquire".equals(name)) {
                acquireSymIdx = i;
            }
        }
        if (sendFuncVa <= 0 || sendFuncSize < 16 || sendFuncSize > 8192
                || fromSymIdx <= 0 || acquireSymIdx <= 0) {
            return null;
        }

        long fromGotVa = 0, acquireGotVa = 0;
        for (int i = 0; i < shnum; ++i) {
            int sh = (int) (shoff + (long) i * shentsize);
            if (readU32Le(elf, sh + 4) != 4) continue; // SHT_RELA
            long rOff = readU64Le(elf, sh + 24);
            long rSize = readU64Le(elf, sh + 32);
            long rEnt = readU64Le(elf, sh + 56);
            if (rEnt < 24 || !checkRange(elf, rOff, rSize)) continue;
            int count = (int) (rSize / rEnt);
            for (int j = 0; j < count; ++j) {
                int entry = (int) (rOff + (long) j * rEnt);
                long target = readU64Le(elf, entry);
                long info = readU64Le(elf, entry + 8);
                int rType = (int) (info & 0xffffffffL);
                int rSym = (int) (info >>> 32);
                if (rType != 1026) continue; // R_AARCH64_JUMP_SLOT
                if (rSym == fromSymIdx) fromGotVa = target;
                else if (rSym == acquireSymIdx) acquireGotVa = target;
            }
        }
        if (fromGotVa == 0 || acquireGotVa == 0) return null;
        if (pltSize < 8 || !checkRange(elf, pltOff, pltSize)) return null;

        long fromPltVa = 0, acquirePltVa = 0;
        for (long off = 0; off + 8 <= pltSize; off += 4) {
            int pOff = (int) (pltOff + off);
            int op0 = readU32Le(elf, pOff);
            int op1 = readU32Le(elf, pOff + 4);
            if ((op0 & 0x9f00001f) != 0x90000010) continue; // adrp x16, ...
            if ((op1 & 0xffc003ff) != 0xf9400211) continue; // ldr x17, [x16, #imm]
            long pc = pltVa + off;
            long page = decodeArm64AdrpPage(pc, op0);
            long gotVa = page + (((long) ((op1 >>> 10) & 0xfff)) << 3);
            long stubVa = (off >= 4 && readU32Le(elf, pOff - 4) == 0xd503245f) ? (pc - 4) : pc; // bti c
            if (gotVa == fromGotVa) fromPltVa = stubVa;
            else if (gotVa == acquireGotVa) acquirePltVa = stubVa;
        }
        if (fromPltVa == 0 || acquirePltVa == 0) return null;

        int funcFileOff = elf64VaToFileOffset(elf, sendFuncVa);
        if (funcFileOff < 0 || !checkRange(elf, funcFileOff, sendFuncSize)) return null;
        return new GlowElfInfo(funcFileOff, sendFuncVa, (int) sendFuncSize, fromPltVa, acquirePltVa);
    }

    private static GlowMatch findByElfSymbols(byte[] elf, boolean allowAlreadyNop) {
        GlowElfInfo info = analyzeElf(elf);
        if (info == null) return null;
        for (int off = 0; off + 4 <= info.funcSize; off += 4) {
            long pc = info.funcVa + off;
            int op = readU32Le(elf, info.funcFileOffset + off);
            if ((op & 0xfc000000) != 0x94000000) continue; // BL
            if (decodeArm64BlTarget(pc, op) != info.fromPltVa) continue;
            int winEnd = Math.min(info.funcSize, off + 4 + 8 * 4);
            int nopOff = -1;
            int nopExpectedOp = 0;
            for (int w = off + 4; w + 4 <= winEnd; w += 4) {
                long wPc = info.funcVa + w;
                int wOp = readU32Le(elf, info.funcFileOffset + w);
                if ((wOp & 0xfc000000) == 0x94000000
                        && decodeArm64BlTarget(wPc, wOp) == info.acquirePltVa) {
                    return new GlowMatch(info.funcFileOffset + w, wOp, "elf-symbols");
                }
                if (allowAlreadyNop && wOp == ARM64_NOP && nopOff < 0) {
                    int expected = encodeArm64Bl(wPc, info.acquirePltVa);
                    if (expected != 0) {
                        nopOff = info.funcFileOffset + w;
                        nopExpectedOp = expected;
                    }
                }
            }
            if (allowAlreadyNop && nopOff >= 0) {
                return new GlowMatch(nopOff, nopExpectedOp, "elf-symbols");
            }
            break;
        }
        return null;
    }

    private static GlowMatch matchByBuildId(byte[] elf) {
        if (elf.length < BUILD_ID_OFFSET + 20) return null;
        for (int i = 0; i < KNOWN_BUILDS.length; ++i) {
            GlowBuild build = KNOWN_BUILDS[i];
            boolean match = true;
            for (int j = 0; j < build.buildId.length; ++j) {
                if (elf[BUILD_ID_OFFSET + j] != build.buildId[j]) {
                    match = false;
                    break;
                }
            }
            if (!match) continue;
            int fileOff = elf64VaToFileOffset(elf, build.acquireVa);
            if (fileOff >= 0) return new GlowMatch(fileOff, build.acquireOp, "build-id");
        }
        return null;
    }

    private static GlowMatch match(byte[] elf, boolean allowAlreadyNop) {
        GlowMatch exact = matchByBuildId(elf);
        if (exact != null) return exact;
        return findByElfSymbols(elf, allowAlreadyNop);
    }

    static boolean isPatchTarget(byte[] data) {
        return match(data, true) != null;
    }

    static boolean verifyCacheCrc(byte[] data, long expectedCrc) {
        GlowMatch exact = matchByBuildId(data);
        if (exact != null) {
            int current = readU32Le(data, exact.fileOffset);
            if (current != ARM64_NOP) return false;
            writeU32Le(data, exact.fileOffset, exact.acquireOp);
            CRC32 crc = new CRC32();
            crc.update(data);
            return crc.getValue() == expectedCrc;
        }
        GlowElfInfo info = analyzeElf(data);
        if (info == null) return false;
        for (int off = 0; off + 4 <= info.funcSize; off += 4) {
            long pc = info.funcVa + off;
            int op = readU32Le(data, info.funcFileOffset + off);
            if ((op & 0xfc000000) != 0x94000000) continue;
            if (decodeArm64BlTarget(pc, op) != info.fromPltVa) continue;
            int winEnd = Math.min(info.funcSize, off + 4 + 8 * 4);
            for (int w = off + 4; w + 4 <= winEnd; w += 4) {
                int wOp = readU32Le(data, info.funcFileOffset + w);
                if ((wOp & 0xfc000000) == 0x94000000
                        && decodeArm64BlTarget(info.funcVa + w, wOp) == info.acquirePltVa) {
                    return false;
                }
            }
            for (int w = off + 4; w + 4 <= winEnd; w += 4) {
                int wOp = readU32Le(data, info.funcFileOffset + w);
                if (wOp != ARM64_NOP) continue;
                int expectedOp = encodeArm64Bl(info.funcVa + w, info.acquirePltVa);
                if (expectedOp == 0) continue;
                writeU32Le(data, info.funcFileOffset + w, expectedOp);
                CRC32 crc = new CRC32();
                crc.update(data);
                if (crc.getValue() == expectedCrc) return true;
                writeU32Le(data, info.funcFileOffset + w, ARM64_NOP);
            }
            return false;
        }
        return false;
    }

    private static String toHex(byte[] data, int off, int len) {
        StringBuilder sb = new StringBuilder(len * 2);
        for (int i = 0; i < len; ++i) {
            int v = data[off + i] & 0xff;
            sb.append(Character.forDigit(v >>> 4, 16));
            sb.append(Character.forDigit(v & 15, 16));
        }
        return sb.toString();
    }

    static boolean patch(byte[] elf) {
        GlowMatch match = match(elf, true);
        if (match != null) {
            int current = readU32Le(elf, match.fileOffset);
            if (current == match.acquireOp) {
                writeU32Le(elf, match.fileOffset, ARM64_NOP);
                Log.i("XRdroid", "Patched " + LIBRARY_NAME + " glow buffer lifetime at 0x"
                        + Integer.toHexString(match.fileOffset) + " (method=" + match.method + ")");
                return true;
            }
            if (current == ARM64_NOP) {
                Log.i("XRdroid", LIBRARY_NAME + " glow buffer lifetime already patched at 0x"
                        + Integer.toHexString(match.fileOffset) + " (method=" + match.method + ")");
                return false;
            }
            Log.w("XRdroid", LIBRARY_NAME + " unexpected opcode 0x" + Integer.toHexString(current)
                    + " at 0x" + Integer.toHexString(match.fileOffset));
            return false;
        }
        if (isArm64ElfBytes(elf) && elf.length >= BUILD_ID_OFFSET + 20) {
            Log.i("XRdroid", LIBRARY_NAME + " build-id=" + toHex(elf, BUILD_ID_OFFSET, 20)
                    + " (no glow patch rule)");
        }
        return false;
    }
}
