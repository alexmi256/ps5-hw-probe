# NOTICE

Third-party code incorporated into this repository, and its attribution.

## BrinooTk/castation — `tooling/probes/gpu_submit.cpp`

`payloads/gpu-smoke` adapts the minimal GPU submission probe from
[BrinooTk/castation](https://github.com/BrinooTk/castation), file
`tooling/probes/gpu_submit.cpp`, which is licensed GPL-3.0 (the same licence as
this repository).

Adapted portions, reimplemented in C11 in `payloads/gpu-smoke/src/main.c` (and
reused by `payloads/gpu-soak/src/main.c`):

- the 16-byte submission descriptor — `gpu_submit.cpp:20-21`
  (`struct Submission { void *words; uint32_t count; uint8_t flag; uint8_t pad[3]; }`);
- the `TYPE3 WRITE_DATA` packet layout — `gpu_submit.cpp:71-75`;
- the cache-flush-before-submit idiom — `gpu_submit.cpp:115-117`.

The original is C++ and writes a hard-coded 32-bit marker (`0x43415354`).
`gpu-smoke` derives a full 64-bit value from `value_seed` and emits two
`WRITE_DATA` packets so the entire value lands in the marker, and replaces the
reference's fixed 2000×1 ms poll with a deadline taken from the configuration
(`fence_timeout_ms`).

`payloads/vram-pattern` reuses the same adapted portions (the 16-byte
submission descriptor and the cache-flush-before-submit idiom) via
`gpu-submit`, but its work is now a compute dispatch rather than packet writes.

## BrinooTk/castation — `tooling/probes/compute_fill.s`

`payloads/vram-pattern/src/compute_fill.s` is adapted from
[BrinooTk/castation](https://github.com/BrinooTk/castation), file
`tooling/probes/compute_fill.s`, licensed GPL-3.0 (the same licence as this
repository). The original is:

```
.text
.p2align 8
.globl shader_start
shader_start:
    v_lshlrev_b32 v0, 2, v0
    v_mov_b32 v1, 0x13579bdf
    global_store_dword v0, v1, s[0:1]
    s_waitcnt vmcnt(0)
    s_endpgm
```

It writes one constant word per thread, with the destination address in user
SGPRs `s[0:1]`, and was assembled and embedded by castation's
`tools/build-gpu-probe.sh` and `tooling/probes/gpu_submit.cpp`.

The adapted version in this repository keeps the instruction sequence, the
wave64/one-word-per-thread shape, the `.p2align 8` entry and the
`global_store_dword`/`s_waitcnt`/`s_endpgm` tail. It changes the interface and
the value written:

- user SGPR `s[0:1]` holds a pointer to a 16-byte parameter block (base
  address, 32-bit pattern seed, word count) instead of the destination itself;
- the workgroup x ID (`s2`, via RSRC2's `TGID_X_EN`) is combined with the local
  thread ID so multiple groups cover a whole region;
- the stored value is `seed + index`, not a constant, so an address permutation
  inside the region is visible on the CPU;
- a count guard masks out threads past the end of the region.

The build invocation is castation's, with the same triple, CPU and attributes:
`llvm-mc-18 -triple=amdgcn-amd-amdhsa -mcpu=gfx1030
-mattr=+wavefrontsize64,-wavefrontsize32 -filetype=obj`, followed by
`llvm-objcopy-18 --dump-section .text=<bin>` and a `.incbin` embed.

`payloads/vram-pattern/src/main.c` also follows castation's
`tooling/probes/gpu_submit.cpp` and `gpu_memory.cpp` for the `SET_SH_REG`
command stream, the `DISPATCH_DIRECT` and `WRITE_DATA` packet shapes, the
completion-marker fence, and the cache-flush-before-submit idiom. The payload
replaces castation's fixed 2 s marker poll with a deadline from the
configuration (`fence_timeout_ms`), adds the AGC lifecycle from issue #24, and
verifies the whole region with this repository's own verifier.
