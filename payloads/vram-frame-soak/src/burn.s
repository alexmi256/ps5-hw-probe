// vram-frame-soak burn kernel.
//
// The compute fill kernel writes one word per thread and exits; it cannot draw
// title-scale power because it finishes in a few hundred microseconds. This
// kernel exists to keep the CUs busy for a configurable number of iterations so
// the harness can hold the console at a load regime the crashing titles
// actually reached (issue #50).
//
// Assembled the same way as vram-pattern's compute_fill.s:
//
//   llvm-mc-18 -triple=amdgcn-amd-amdhsa -mcpu=gfx1030 \
//       -mattr=+wavefrontsize64,-wavefrontsize32 -filetype=obj burn.s
//   llvm-objcopy-18 --dump-section .text=burn.bin burn.o
//
// The parameter block is the extended form of vram-pattern's:
//
//   offset 0x00  u64  base           surface the final pattern is written to
//   offset 0x08  u32  seed           first pattern word
//   offset 0x0c  u32  count          number of 32-bit words in the surface
//   offset 0x10  u32  iters          dependent-loop iterations per thread
//   offset 0x14  u32  stride         global walk stride, in words (< count)
//   offset 0x18  u64  scratch_base   GPU-visible scratch walk target
//   offset 0x20  u32  scratch_words  words in the scratch region (power of two)
//   offset 0x24  u32  reserved
//
// User SGPRs: parameter-block pointer s[0:1].
// Workgroup x ID: s2 (TGID_X_EN, set by the payload's RSRC2 user-data count).
// Local x ID: v0.
//
// Per-thread work:
//
//   1. a dependent integer chain (multiply, add, xor) that feeds the next
//      iteration, so a scheduler cannot collapse it;
//   2. an FP chain that consumes the integer result and feeds itself, so the
//      vector FP pipes are loaded too;
//   3. an LDS atomic add into the workgroup's local data store;
//   4. a strided global read from the surface and a strided global write to the
//      scratch region, both wrapped in-bounds every iteration.
//
// The strided walk reads the verified surface but never writes it: a racing
// write from another thread would make the CPU's final expected pattern
// nondeterministic. The write half targets the payload's own scratch region,
// which the verifier does not look at. After the loop each thread writes
// seed + tid to its own word, so the surface is verifiable exactly like a fill
// dispatch. A run with burn_iters=0 would therefore look like a fill; the
// payload clamps iters to at least 1 and records it.
//
// In-bounds is structural: `count` and `scratch_words` are exact region sizes,
// `stride` is smaller than both, and each walk index is advanced then wrapped
// with one subtract. The payload never asks the kernel to address anything it
// did not allocate.
.text
.p2align 8
.globl shader_start
shader_start:
    // Global thread id: workgroup id * 64 + local id.
    s_lshl_b32 s3, s2, 6
    v_add_nc_u32 v0, s3, v0

    // Load the parameter block.
    s_load_dwordx2 s[4:5], s[0:1], 0x0   // base
    s_load_dword s6, s[0:1], 0x8         // seed
    s_load_dword s7, s[0:1], 0xc         // count (words)
    s_load_dword s8, s[0:1], 0x10        // iters
    s_load_dword s9, s[0:1], 0x14        // stride (words)
    s_load_dwordx2 s[10:11], s[0:1], 0x18 // scratch base
    s_load_dword s12, s[0:1], 0x20       // scratch words
    s_waitcnt lgkmcnt(0)

    // Threads past the end of the surface do nothing at all.
    v_cmp_lt_u32_e64 vcc, v0, s7
    s_and_b64 exec, exec, vcc

    // Per-thread state. v0 stays the thread id for the whole kernel.
    v_mov_b32 v1, s6              // integer accumulator = seed ...
    v_xor_b32 v1, v1, v0          // ... mixed with the thread id
    v_cvt_f32_u32 v2, v1          // FP accumulator starts from the same value
    v_mov_b32 v5, 0x3f800001      // 1.0000001
    v_mov_b32 v6, 0x3f000000      // 0.5
    v_mul_f32 v2, v2, v5
    v_add_f32 v2, v2, v6
    v_mov_b32 v3, v0              // global read index
    // The scratch region is much smaller than the surface, so the write index
    // must start inside it. scratch_words is a power of two by construction
    // (16 KiB = 4096 words), hence the mask.
    s_sub_u32 s14, s12, 1
    v_mov_b32 v15, s14
    v_and_b32 v4, v0, v15         // scratch write index
    v_mov_b32 v9, 1664525         // LCG multiplier
    v_mov_b32 v10, 1013904223     // LCG addend
    v_mov_b32 v11, s9             // stride, in words
    v_mov_b32 v12, s7             // count, in words
    v_mov_b32 v13, s12            // scratch words

burn_loop:
    // Dependent integer chain: every operation consumes the previous result.
    v_mul_lo_u32 v1, v1, v9
    v_add_nc_u32 v1, v1, v10
    v_xor_b32 v1, v1, v0

    // FP chain: consumes the integer chain and feeds itself.
    v_cvt_f32_u32 v14, v1
    v_add_f32 v2, v2, v14
    v_mul_f32 v2, v2, v5
    v_add_f32 v2, v2, v6

    // LDS traffic. One wave per 64-thread group, so each lane hits a distinct
    // dword in the first 256 bytes of this workgroup's LDS.
    v_and_b32 v8, v0, 63
    v_lshlrev_b32 v8, 2, v8
    ds_add_u32 v8, v1

    // Strided global read from the verified surface.
    v_lshlrev_b32 v7, 2, v3
    global_load_dword v7, v7, s[4:5]
    s_waitcnt vmcnt(0)

    // Strided global write to our own scratch region (never the surface).
    v_add_nc_u32 v7, v7, v1
    v_lshlrev_b32 v8, 2, v4
    global_store_dword v8, v7, s[10:11]

    // Advance and wrap both walk indices. `stride` is strictly smaller than
    // both region sizes, so a single conditional subtract is enough.
    v_add_nc_u32 v3, v3, v11
    v_cmp_ge_u32_e64 vcc, v3, v12
    v_sub_nc_u32 v15, v3, v12
    v_cndmask_b32_e64 v3, v3, v15, vcc
    v_add_nc_u32 v4, v4, v11
    v_cmp_ge_u32_e64 vcc, v4, v13
    v_sub_nc_u32 v15, v4, v13
    v_cndmask_b32_e64 v4, v4, v15, vcc

    s_add_i32 s8, s8, -1
    s_cmp_lg_u32 s8, 0
    s_cbranch_scc1 burn_loop

    // Final pattern write: seed + tid, exactly the value a fill dispatch
    // produces, so the CPU verifier's expectation is unchanged.
    v_lshlrev_b32 v8, 2, v0
    v_add_nc_u32 v1, s6, v0
    global_store_dword v8, v1, s[4:5]
    s_waitcnt vmcnt(0)
    s_waitcnt lgkmcnt(0)
    s_endpgm
