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
submission descriptor, the `TYPE3 WRITE_DATA` packet layout, and the
cache-flush-before-submit idiom) via `gpu-smoke`, batching many two-packet
marker writes into bounded submissions over a large pattern-filled allocation.
