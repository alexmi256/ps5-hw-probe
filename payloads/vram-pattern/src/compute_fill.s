// vram-pattern compute fill.
//
// Adapted from BrinooTk/castation tooling/probes/compute_fill.s (GPL-3.0, the
// same licence as this repository) and assembled the way castation's
// tools/build-gpu-probe.sh assembles it:
//
//   llvm-mc-18 -triple=amdgcn-amd-amdhsa -mcpu=gfx1030 \
//       -mattr=+wavefrontsize64,-wavefrontsize32 -filetype=obj compute_fill.s
//   llvm-objcopy-18 --dump-section .text=<bin> compute_fill.o
//
// The original writes the constant 0x13579bdf at base + 4*thread_id and takes
// the base address in user SGPRs s[0:1]. This version reads a 16-byte
// parameter block instead, so one dispatch can cover a whole region and the
// CPU can tell a bad write from a missing one:
//
//   offset 0x00  u64  base    address the pattern is written to
//   offset 0x08  u32  seed    first pattern word
//   offset 0x0c  u32  count   number of 32-bit words to write
//
// Word i holds seed + i (32-bit wrap). A constant fill would verify as clean
// under an address permutation inside the region; a value that names its own
// index does not.
//
// User SGPRs: parameter-block pointer s[0:1].
// Workgroup x ID: s2 (TGID_X_EN, set by the payload's RSRC2 user-data count).
// Local x ID: v0. One-dimensional groups of 64 threads, one word per thread.
.text
.p2align 8
.globl shader_start
shader_start:
    s_lshl_b32 s3, s2, 6
    v_add_nc_u32 v0, s3, v0
    s_load_dwordx2 s[4:5], s[0:1], 0x0
    s_load_dword s6, s[0:1], 0x8
    s_load_dword s7, s[0:1], 0xc
    s_waitcnt lgkmcnt(0)
    v_cmp_lt_u32_e64 vcc, v0, s7
    s_and_b64 exec, exec, vcc
    v_add_nc_u32 v1, s6, v0
    v_lshlrev_b32 v0, 2, v0
    global_store_dword v0, v1, s[4:5]
    s_waitcnt vmcnt(0)
    s_endpgm
