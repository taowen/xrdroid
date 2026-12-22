// SPDX-License-Identifier: GPL-3.0-or-later
//
// Pure classic-BPF program writer and rule compiler shared by the Android
// seccomp engine and its host-side test.  No Linux headers are required here
// (the values are part of the stable seccomp/sock_filter ABI); xr_seccomp.cpp
// static_asserts the instruction layout against the NDK's sock_filter.
//
// Rule model, mirrored from libnative 0x334904 / 0x335138:
//
//   rule:   { nr, optional 64-bit argument match, action, ip_scoped }
//   action: ALLOW, ERRNO(errno), TRAP (SIGSYS)
//
// Every program starts with the arm64 architecture gate.  An IP-scoped rule
// returns its action only when seccomp_data.instruction_pointer is outside
// every trusted piece; inside a piece the program returns ALLOW.  Ranges are
// split on 4 GiB boundaries (0x334738) because classic BPF compares 32 bits.
#pragma once

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace venture::xr_seccomp::bpf {

// seccomp_data is fixed by the kernel ABI: nr, arch, instruction_pointer
// (64-bit) and six 64-bit syscall arguments.
inline constexpr uint32_t kOffArch = 4;
inline constexpr uint32_t kOffNr = 0;
inline constexpr uint32_t kOffIpLow = 8;
inline constexpr uint32_t kOffIpHigh = 12;
inline constexpr uint32_t kOffArgs = 16;

inline constexpr uint32_t kRetErrno = 0x00050000u;       // SECCOMP_RET_ERRNO
inline constexpr uint32_t kRetTrap = 0x00030000u;        // SECCOMP_RET_TRAP
inline constexpr uint32_t kRetAllow = 0x7fff0000u;       // SECCOMP_RET_ALLOW
inline constexpr uint32_t kAuditArchAarch64 = 0xc00000b7u;

inline constexpr uint16_t kOpLdWordAbs = 0x0020u; // BPF_LD|BPF_W|BPF_ABS
inline constexpr uint16_t kOpJeq = 0x0015u;       // BPF_JMP|BPF_JEQ|BPF_K
inline constexpr uint16_t kOpJge = 0x0035u;       // BPF_JMP|BPF_JGE|BPF_K
inline constexpr uint16_t kOpJa = 0x0005u;        // BPF_JMP|BPF_JA
inline constexpr uint16_t kOpRet = 0x0006u;       // BPF_RET|BPF_K

// Layout matches struct sock_filter.
struct Instruction {
  uint16_t code;
  uint8_t jt;
  uint8_t jf;
  uint32_t k;
};

struct Range {
  uint64_t begin = 0;
  uint64_t end = 0;
};

struct Rule {
  uint32_t nr;
  int arg_index;       // -1: only the syscall number; 0..5: compare args[index]
  uint64_t arg_value;  // compared as low and high 32-bit words
  uint32_t action;     // SECCOMP_RET_* when the rule fires
  bool ip_scoped;      // fire only outside every trusted instruction range
};

class Program {
public:
  static constexpr int kMaxInstructions = 4096; // BPF_MAXINSNS
  Instruction code[kMaxInstructions]{};
  int size = 0;

  int emit(uint16_t op, uint8_t jt, uint8_t jf, uint32_t k) {
    if (size >= kMaxInstructions)
      throw std::runtime_error("BPF program exceeds BPF_MAXINSNS");
    code[size] = Instruction{op, jt, jf, k};
    return size++;
  }
  int load(uint32_t offset) { return emit(kOpLdWordAbs, 0, 0, offset); }
  int equal(uint32_t value) { return emit(kOpJeq, 0, 0, value); }
  int at_least(uint32_t value) { return emit(kOpJge, 0, 0, value); }
  int jump_always() { return emit(kOpJa, 0, 0, 0); }
  void ret(uint32_t action) { emit(kOpRet, 0, 0, action); }

  // Conditional jumps use an 8-bit relative offset; always validate it.
  void patch(int index, bool when_true, int target) {
    if (index < 0 || index >= size) throw std::runtime_error("invalid BPF jump index");
    const int delta = target - index - 1;
    if (delta < 0 || delta > 255)
      throw std::runtime_error("BPF conditional jump exceeds 8-bit range");
    if (when_true)
      code[index].jt = static_cast<uint8_t>(delta);
    else
      code[index].jf = static_cast<uint8_t>(delta);
  }
  // BPF_JA carries a full 32-bit forward offset in k.
  void patch_always(int index, int target) {
    if (index < 0 || index >= size || target <= index)
      throw std::runtime_error("invalid BPF unconditional jump");
    code[index].k = static_cast<uint32_t>(target - index - 1);
  }
};

// Platform gate shared by every stage (0x334904 prologue, bytes
// `20 00 00 00 04`, `15 01 00 b7 00 00 c0`, `06 00 00 00 00 00 ff 7f`):
// only arm64 enters the rule table; any other architecture is allowed so a
// process migrating to a different personality cannot be killed by the gate.
inline void emit_prologue(Program& program) {
  program.load(kOffArch);
  const int arm64 = program.equal(kAuditArchAarch64);
  program.ret(kRetAllow);
  program.patch(arm64, true, program.size);
}

// Emit the "instruction pointer inside a trusted piece -> ALLOW" test.  A
// piece either lies inside one 4 GiB word (both halves compared) or ends on
// a 4 GiB boundary (any low word >= begin's low word is inside).
inline void emit_pc_whitelist(Program& program, const Range* pieces, int piece_count,
                              std::vector<int>& allow_jumps) {
  for (int i = 0; i < piece_count; ++i) {
    const uint32_t begin_hi = static_cast<uint32_t>(pieces[i].begin >> 32);
    const uint32_t begin_lo = static_cast<uint32_t>(pieces[i].begin);
    const uint32_t end_hi = static_cast<uint32_t>(pieces[i].end >> 32);
    const uint32_t end_lo = static_cast<uint32_t>(pieces[i].end);

    program.load(kOffIpHigh);
    const int hi_equal = program.equal(begin_hi);
    program.load(kOffIpLow);
    const int lo_at_least = program.at_least(begin_lo);

    std::vector<int> next_piece;
    if (end_hi == begin_hi) {
      const int end_at_least = program.at_least(end_lo);
      next_piece.push_back(end_at_least); // ip_low >= end_low: try next piece
      allow_jumps.push_back(program.jump_always()); // ip_low < end_low: inside
    } else {
      allow_jumps.push_back(program.jump_always()); // boundary-ended piece
    }

    const int after = program.size;
    program.patch(hi_equal, false, after);
    program.patch(lo_at_least, false, after);
    for (int jump : next_piece) program.patch(jump, true, after);
  }
}

// Compile rules in order.  A matching IP-scoped rule checks the trusted
// pieces and returns ALLOW if the PC is inside one, otherwise the rule's
// action.  Non-matching rules fall through; the trailing instruction allows.
inline void emit_rules(Program& program, const Rule* rules, int rule_count,
                       const Range* pieces, int piece_count) {
  for (int i = 0; i < rule_count; ++i) {
    const Rule& rule = rules[i];
    std::vector<int> miss;

    program.load(kOffNr);
    miss.push_back(program.equal(rule.nr));
    if (rule.arg_index >= 0) {
      if (rule.arg_index > 5) throw std::runtime_error("seccomp argument index out of range");
      const uint32_t offset = kOffArgs + static_cast<uint32_t>(rule.arg_index) * 8;
      program.load(offset);
      miss.push_back(program.equal(static_cast<uint32_t>(rule.arg_value)));
      program.load(offset + 4);
      miss.push_back(program.equal(static_cast<uint32_t>(rule.arg_value >> 32)));
    }

    std::vector<int> allow_jumps;
    if (rule.ip_scoped) emit_pc_whitelist(program, pieces, piece_count, allow_jumps);

    program.ret(rule.action);
    if (rule.ip_scoped) {
      const int allow = program.size;
      program.ret(kRetAllow);
      for (int jump : allow_jumps) program.patch_always(jump, allow);
    }
    const int next_rule = program.size;
    for (int jump : miss) program.patch(jump, false, next_rule);
  }
  program.ret(kRetAllow);
}

// Split [begin, end) into pieces that do not cross a 4 GiB boundary
// (0x334738).  Returns the number of pieces; throws when capacity is short.
inline int split_4g(uint64_t begin, uint64_t end, Range* out, int capacity) {
  int count = 0;
  while (begin < end) {
    const uint64_t boundary =
        (static_cast<uint64_t>(static_cast<uint32_t>(begin >> 32) + 1u)) << 32;
    const uint64_t piece_end = (boundary <= begin || boundary >= end) ? end : boundary;
    if (count >= capacity) throw std::runtime_error("too many trusted range pieces");
    out[count++] = Range{begin, piece_end};
    begin = piece_end;
  }
  return count;
}

}  // namespace venture::xr_seccomp::bpf
