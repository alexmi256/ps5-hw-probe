# Spike: can AGC be driven from a payload?

**Issue:** #6 — the Q2 spike. Does GPU work require a packaged native app
(`PPSAxxxxx`), or can `libSceAgc` be opened from a *payload* (an ELF sent to
`elfldr`)?

**Answer: `payload-works`.**

`libSceAgc` and `libSceAgcDriver` can be `dlopen`ed from a payload process,
`sceAgcInit` returns `0`, and a GPU command submitted through
`sceAgcDriverSubmitDcb` is confirmed to execute and write back to CPU-visible
memory. The "AGC needs a title" working assumption in `docs/00-brief.md` Q2 is
refuted. The evidence is two independent, primary hardware receipts (one of them
on firmware **13.60**, the version this repository works against), plus the SDK
itself shipping the import stubs.

Nothing in this spike was run on the console under test (192.168.8.170 is off
limits). The conclusion below rests on the cited public sources; section 7 lists
exactly what was not determined from source alone.

---

## Summary

- **`payload-works`** — AGC does **not** need a packaged native app. A payload
  can `dlopen("libSceAgc.sprx")` / `"libSceAgcDriver.sprx"`, call
  `sceAgcInit(&state, size)` (returns `0`), and submit a `WRITE_DATA` command
  through `sceAgcDriverSubmitDcb` that the GPU executes and writes back to
  CPU-visible memory. Confirmed on hardware by `BrinooTk/castation` (compute
  shader + textured triangle, 0/65536 mismatches) and on **firmware 13.60** by
  an `AnyPS5` measurement.
- **No header in the SDK** — bring declarations (or `dlsym` by name); the SDK
  already ships the `libSceAgc.so` / `libSceAgcDriver.so` / `libSceVideoOut.so`
  import stubs and the `hello_dlfcn` sample proves the load mechanism.
- **M3/M4 stay payloads.** No `eboot.bin`/FSELF/signing. The clear/copy smoke
  test needs no shaders; only drawing needs `amdllpc -gfxip=10.1.3`.
- **Unresolved from source:** whether this specific console's 13.60 build
  behaves the same (§5 is the one experiment that settles it), why the
  absolute-path+`RTLD_NOW` load hung, and long-run (soak) stability from a
  payload.
- **Load by basename with `RTLD_LAZY`**; never load `/system/common/lib/…`
  with `RTLD_NOW` (known hang).

---

## 1. The answer, and what it is not

| claim | status |
|---|---|
| A payload can `dlopen` a Sony SCE library and `dlsym` a Sony function | proven by the SDK's own sample (`samples/hello_dlfcn`) |
| `dlopen("libSceAgc.sprx")` / `"libSceAgcDriver.sprx")` succeeds in a payload | proven on hardware (castation) |
| `sceAgcInit(&state, size)` returns `0` in a payload process | proven on hardware (castation; AnyPS5 on 13.60) |
| `sceAgcDriverSubmitDcb` executes a command that writes GPU→CPU memory | proven on hardware (castation, `GPU_WRITE_CONFIRMED`) |
| compute shaders and a textured triangle run from a payload | proven on hardware (castation, `0/65536` mismatches) |
| a *title* (`PPSAxxxxx`) is required to initialise AGC | **false** — it is sufficient, not necessary |

The reference implementation `ps5-agc-gears` is a native title **by choice**,
not because AGC refuses to run otherwise. Its `main()` exercises the same three
modules a payload can reach (`libSceAgc`, `libSceAgcDriver`, `libSceVideoOut`),
and every one of those modules is already an import stub in the payload SDK.

### The one real blocker this spike removes, and the ones it does not

- **Removed:** the "native app package" fork in the plan. M3/M4 stay payloads.
- **Still real, and unrelated:** shader *compilation* is still a dependency for
  anything that draws (`amdllpc -gfxip=10.1.3`, `docs/02-architecture.md:104`).
  But a clear/copy smoke test needs **no shaders at all** — it is a bare
  `WRITE_DATA` packet, which is what the castation receipt demonstrates.

---

## 2. What AGC initialisation actually requires

The exact call order from the reference title, `ps5-agc-gears`
(`native/main.c:488-766`), reduced to the parts a GPU test needs:

1. Load the AGC sysmodule: `sceSysmoduleLoadModuleInternal(0x80000094)`
   (`native/main.c:517`, module id at `:32`).
2. Obtain a graphics context: `sceAgcInit(&state, sizeof(state))`
   (`native/main.c:521`).
3. Allocate GPU-visible direct memory: `sceKernelAllocateMainDirectMemory`
   + `sceKernelMapDirectMemory` (protection `0x33`, memory type `0x0c`)
   (`native/main.c:125-131`); command buffers additionally use
   `sceKernelReserveVirtualRange` + `sceKernelBatchMap` (`:134-159`).
4. Build a command buffer and submit it: `sceAgcDriverSubmitDcb(&desc)`
   followed by `sceAgcSuspendPoint()` (`native/ps5_agc_native.c:96-97`).
5. Wait on a GPU-written fence (an 8-DWORD release-fence packet,
   `src/ps5_present.c:47-50`) and/or a VideoOut flip event.
6. Teardown: `sceSysmoduleUnloadModuleInternal(0x80000094)`
   (`native/main.c:463-465`).

Steps that are **presentation-only** and not required to prove the GPU executes
a command: `sceVideoOutOpen` (`src/ps5_videoout.c:26`), the flip events, and
`sceAgcCreateShader` / `sceAgcLinkShaders` (`native/main.c:599-611`). A clear /
copy / readback test needs only steps 1–5.

The declaration the clean-room header uses (`include/ps5_agc.h:18`) is the
pointer+size form that matters:

```c
int32_t sceAgcInit(void *state, uint32_t size);
```

---

## 3. Evidence

### 3.1 The SDK ships the imports a payload needs (and no headers)

The local checkout `/home/alex/ps5build/ps5-payload-sdk` has, in
`target/lib/`:

```
libSceAgc.so           libSceAgcDriver.so     libSceGnmDriver.so
libSceGnmDriverForNeoMode.so   libSceVideoOut.so   libSceGLSlimVSH.so
libSceSysmodule.so     libSceNotification.so  ...
```

These are link-time import stubs (small, no implementation): `libSceAgc.so` is
25,864 bytes and exports the full AGC symbol set, including
`sceAgcInit`, `sceAgcCreateShader`, `sceAgcLinkShaders`, `sceAgcDcbDrawIndexAuto`,
`sceAgcDcbDmaData`, `sceAgcDcbClearState`, `sceAgcSuspendPoint` (confirmed with
`readelf --dyn-syms`). `libSceAgcDriver.so` exports `sceAgcDriverSubmitDcb`,
`sceAgcDriverSubmitCommandBuffer`, `sceAgcDriverWaitUntilSafeForRendering`,
`sceAgcDriverRegisterOwner`, etc. The direct-memory syscalls a GPU probe needs
are all in `libkernel.so`: `sceKernelAllocateDirectMemory`,
`sceKernelAllocateMainDirectMemory`, `sceKernelMapDirectMemory`,
`sceKernelReleaseDirectMemory`, `sceKernelBatchMap`,
`sceKernelReserveVirtualRange`, `sceKernelGetDirectMemorySize`.

There are **no AGC headers** in the SDK: a grep for `SceAgc` / `sceAgc` over the
whole tree matches only a false positive in `netinet6/in6_var.h:178`
(`ifs6_out_fragcreat`). The headers that do exist under `target/include/ps5/`
are `iommu.h`, `kernel.h`, `klog.h`, `mdbg.h`, `nid.h`, `payload.h` — none of
them graphics. This is an inconvenience (bring your own declarations), not a
blocker: `ps5-agc-gears` ships clean-room declarations, and `nid.h:26` gives the
name→NID encoder used to call Sony functions by NID if needed:

```c
char* nid_encode(const char *sym, char buf[12]);
```

### 3.2 A payload can already `dlopen` Sony libraries — it is the SDK's own sample

`samples/hello_dlfcn/main.c` loads a Sony library and resolves a Sony symbol by
name, from inside a payload:

```c
// samples/hello_dlfcn/main.c:53
if(!(libSceRandom=dlopen("libSceRandom.sprx", RTLD_LAZY))) {
// samples/hello_dlfcn/main.c:58
if(!(sceRandomGetRandomNumber=dlsym(libSceRandom, "sceRandomGetRandomNumber"))) {
```

This is exactly the mechanism `castation` reused for AGC (see 3.4), and it is
delivered the same way this repository delivers payloads: the SDK's
`prospero-deploy` → `elfldr` on TCP 9021 (`samples/hello_dlfcn/Makefile`,
`PS5_PORT ?= 9021`).

### 3.3 The reference implementation is a title, and says so

`ps5-agc-gears` is explicit that it packages as a native app:

```c
// native/stubs/libSceAgc.c:1-2
/* Link-time facade. The native module loader resolves these imports from
 * libSceAgc at runtime; no implementation is shipped in this stub. */
```

```
// sce_sys/param.json:35
"titleId": "PPSA99997",
```

```markdown
<!-- README.md:126-127 -->
The application identity `PPSA99997` is a local development identifier, not an
official Sony assignment.
```

Its build (`tools/build_native.sh`) compiles against **the same
`ps5-payload-sdk`** this repository uses (`$sdk/bin/prospero-clang18`,
`$sdk/target/lib/*.so`), then wraps the result in a native `eboot.bin`/FSELF and
signs it. The AGC imports it links are the same import stubs a payload links.
Nothing in its call order is title-specific except the packaging.

### 3.4 Primary receipt: AGC init and a GPU write, from a *payload*

The `BrinooTk/castation` repository (a Flycast emulator project) ships GPU
probes built **as ELF payloads** (`tools/build-gpu-probe.sh` compiles with
`$sdk/bin/prospero-clang++`, output `build/probes/gpu-*.elf`, run via `hbldr`).
`tooling/probes/gpu_submit.cpp`:

```c
// tooling/probes/gpu_submit.cpp:46-51
void *agc=dlopen("libSceAgc.sprx",RTLD_LAZY);
void *driver=dlopen("libSceAgcDriver.sprx",RTLD_LAZY);
if (!agc || !driver) { std::fprintf(log,"module load failed\n"); return 2; }
auto init=reinterpret_cast<int(*)(void*,uint32_t)>(dlsym(agc,"sceAgcInit"));
auto submit=reinterpret_cast<int(*)(Submission*)>(dlsym(driver,"sceAgcDriverSubmitDcb"));
auto suspend=reinterpret_cast<int(*)()>(dlsym(agc,"sceAgcSuspendPoint"));
```

```c
// tooling/probes/gpu_submit.cpp:53-56
uint64_t state=0;
int result=init(&state,sizeof(state));
std::fprintf(log,"init=%08x\n",result);
if(result) return 4;
```

It then allocates 1 MiB of direct memory (type `12`, protection `0x33`), emits a
GCN `WRITE_DATA` packet (`0xc0033700 …`, `gpu_submit.cpp:71-75`), submits it via
`sceAgcDriverSubmitDcb` with a 16-byte descriptor (`:118`), calls
`sceAgcSuspendPoint`, and polls for the GPU-written marker. The hardware receipt
(`docs/GPU_PRIMEIRO_COMANDO.md`, console 192.168.1.103, 2026-09-05):

```text
init=00000000
allocate=00000000
map=00000000
submit: initial=00000000 expected=43415354
submit returned=00000000
suspend returned=00000000
marker=43415354 GPU_WRITE_CONFIRMED
```

The same doc states the conclusion directly: **"`sceAgcInit` retornou zero no
processo de payload."** ("`sceAgcInit` returned zero in the payload process.")
A follow-up run validated a project-authored compute shader and a textured
triangle with a full readback, zero mismatches
(`docs/GPU_TRIANGULO_TEXTURIZADO.md`):

```text
triangle: mismatches=0/65536 GPU_TEXTURED_TRIANGLE_CONFIRMED
```

### 3.5 Corroboration on firmware 13.60

The `boykopovar/AnyPS5` issue #4808 records an independent measurement on the
same firmware this repository targets. Comment by `hugodearaujo` (Oct 2026):

> Measured on my PS5 (firmware 13.60) from a homebrew payload:
> `dlopen("libSceAgc.sprx")`, `sceAgcInit` resolved by NID `kW3GLb7QfPg` …
> **`sceAgcInit(&buf, 8)` returns 0** and writes nothing …

### 3.6 A trap already documented: load by basename, lazily

The first castation probe loaded `/system/common/lib/libSceAgc.sprx` by absolute
path with `RTLD_NOW` and **hung**; the working probe uses the bare basename with
`RTLD_LAZY`, exactly as `hello_dlfcn` does
(`docs/DESEMPENHO_E_GPU.md:51-52`, `docs/GPU_PRIMEIRO_COMANDO.md`). The two
differences were not isolated, so the rule is: `dlopen("libSceAgc.sprx",
RTLD_LAZY)`.

---

## 4. What a payload needs, and what changes about M3/M4

Because the answer is `payload-works`, the minimum alternative (a native-app
package) is **not required**. The minimum a payload needs to prove the GPU
executes a command is:

1. `dlopen("libSceAgc.sprx", RTLD_LAZY)` and `dlopen("libSceAgcDriver.sprx",
   RTLD_LAZY)`; `dlsym` `sceAgcInit`, `sceAgcDriverSubmitDcb`,
   `sceAgcSuspendPoint`.
2. `sceAgcInit(&state, sizeof(state))` → expect `0`.
3. `sceKernelAllocateDirectMemory` + `sceKernelMapDirectMemory` (≈1 MiB, type
   `12`, protection `0x33`).
4. Emit a `WRITE_DATA` (or `DMA_DATA`) packet into that mapping; submit via
   `sceAgcDriverSubmitDcb`; `sceAgcSuspendPoint`; poll the written marker with a
   bounded deadline.
5. Read back, verify, write the flat-file record, `return` from `main`.

No VideoOut, no shaders, no flip events, no title CRT. Presentation (M4's
readback of a *presented* surface) would additionally need `sceVideoOutOpen` +
`sceVideoOutRegisterBuffers2`, which `castation` already links from a payload
(`gpu-triangle.elf`, `-lSceVideoOut`).

**Impact on the plan** (`docs/04-delivery-plan.md`):

- **M3 `gpu-smoke` (issue #7) stays a payload.** No `eboot.bin`, no FSELF, no
  signing, no `sce_sys/param.json`. The issue map's "blocked by 6" now resolves
  to "build the probe as a payload".
- **M4 `vram-pattern` (issue #9) stays a payload.** GPU-written surface, read
  back through the CPU mapping, verified with the same `common/patterns.c`.
- The only remaining M3 dependency is the shader compiler **if** M3 is expanded
  to a draw; the clear/copy smoke test does not need it.
- The flat-file output contract (`docs/02-architecture.md:122-133`) is
  unaffected: the probe appends to `/data/probe-gpu-smoke.log` and the runner
  `RETR`s that exact path.

One observation to carry forward, not yet explained by source: the title path
loads `sceSysmoduleLoadModuleInternal(0x80000094)` before `sceAgcInit`
(`native/main.c:517`), while the working payload receipt did **not** — `dlopen`
+ `sceAgcInit` + submit succeeded without an explicit sysmodule load. Presumably
the payload host process (the loader/system context) already has the module
resident. The first experiment below should try without it, and add it only if
`sceAgcInit` fails.

---

## 5. Proposed first experiment (< 5 minutes at the console)

Goal: confirm `dlopen` + `sceAgcInit` on *this* console (13.60), then confirm a
single GPU write. Two tracks; Track A reuses proven public code verbatim, Track B
is the issue-#7 probe this repo will own.

### Track A — reproduce the castation receipt (zero new code)

```bash
# 1. On the dev machine (not the console):
git clone https://github.com/BrinooTk/castation /tmp/castation
export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk        # or ~/ps5build/ps5-payload-sdk
cd /tmp/castation && bash tools/build-gpu-probe.sh
# produces build/probes/gpu-capabilities.elf and build/probes/gpu-submit.elf

# 2. Ensure the probe's log dir exists on the console (FTP can't mkdir):
#    if /data/Castation does not exist, either create it with an existing
#    filesystem payload, or patch the fopen path in gpu_submit.cpp:36-43
#    to /data/probe-agc-spike.log and rebuild.

# 3. Load the capability probe (three runs, one per arg):
tools/run.sh /tmp/castation/build/probes/gpu-capabilities.elf control   # control
tools/run.sh /tmp/castation/build/probes/gpu-capabilities.elf agc       # AGC
tools/run.sh /tmp/castation/build/probes/gpu-capabilities.elf driver    # driver

# 4. Fetch the receipt:
#    RETR /data/Castation/gpu-capabilities.log

# 5. Load the submit probe and fetch its receipt:
tools/run.sh /tmp/castation/build/probes/gpu-submit.elf
#    RETR /data/Castation/gpu-submit.log
```

### Track B — the issue-#7 minimal probe (this repo's contract)

Build a payload whose `main` does exactly the five steps in section 4, writes
`key=value` records and a `RESULT:` line to `/data/probe-agc-spike.log`, and
`return`s. The source follows `samples/hello_dlfcn/main.c:53-58` for loading and
`castation/tooling/probes/gpu_submit.cpp:71-129` for the `WRITE_DATA` packet and
submit, with `std::fopen` replaced by the repo's `common/probe.c` logger.

```bash
export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
make -C payloads/gpu-smoke                 # the issue-#7 payload
tools/run.sh payloads/gpu-smoke/gpu-smoke.elf
#    RETR /data/probe-agc-spike.log
```

### Expected output and what each outcome means

```
module=libSceAgc.sprx load=ok
module=libSceAgcDriver.sprx load=ok
agc_init=00000000
direct_allocate=00000000 direct_map=00000000
submit=00000000 suspend=00000000
marker=43415354 status=GPU_WRITE_CONFIRMED
RESULT: PASS
```

| observed | verdict | meaning |
|---|---|---|
| `agc_init=00000000` and `GPU_WRITE_CONFIRMED` | confirms **payload-works** | Q2 is settled; build M3/M4 as payloads |
| `agc_init=00000000` but `marker` never changes | `RESULT: FAIL` + hang | the GPU command path is the fault the console is chasing — that is *data*, see §6 |
| `agc_init=8xxx…` non-zero (module loaded but init refused) | contradicts this spike | the console's 13.60 build differs from the receipts; re-check the SDK/firmware pair, then fall back to the native-app route |
| `module load failed` / `missing API` | contradicts §3.1 | the loader process lacks the module; retry by basename + `RTLD_LAZY`, then try `sceSysmoduleLoadModuleInternal(0x80000094)` first |
| `direct_allocate` non-zero | allocation refused | not an AGC question; the direct-memory budget differs, retry with a smaller/type-12 region |

Track A's `gpu-capabilities.elf agc` run already distinguishes "module loads,
`sceAgcInit` returns 0" from "module loads, init refused", which is the cheapest
possible refutation of this spike.

---

## 6. Risks, and the safe ordering

**The console is the artefact under test and it freezes** (`docs/02-architecture.md:138-159`).
The exact failure a `gpu-soak` would reproduce — `GPU_FAULT_SUSPENDPOINT_TIMEOUT`
— is a hard freeze (Mode B), and the `WRITE_DATA` submit is the first step toward
triggering it. Safe ordering:

1. **Probe first, submit last.** Run the capability probe (load + `dlsym` +
   `sceAgcInit`) before ever submitting a command. A refused `sceAgcInit` is a
   clean `SKIP`/`FAIL`; it cannot hang the GPU.
2. **One submit, one bounded wait.** The marker poll must have a deadline
   (~2 s, as in `gpu_submit.cpp:125`). On timeout, do **not** unmap/release the
   direct memory (the GPU may still hold it — `gpu_submit.cpp:155-159` guards
   this); just write the record and `return`. A `return` from `main`, never
   `exit()`/`atexit` (`AGENTS.md` rule 4).
3. **Do not auto-retry.** One silent console = one power-cycle decision by the
   owner, not a retry loop (`docs/02-architecture.md:146-151`).
4. **Record state before acting.** The runner already logs reachability, ports,
   loader version and firmware (`docs/02-architecture.md:154`); the firmware
   line is what makes a 13.60 result comparable to the receipts in §3.
5. **Order M3 as: clear/copy smoke → repeated submissions (soak) → shader draw.**
   Each step only runs after the previous one fences cleanly. Never start with
   thousands of submissions.

Concrete crash/hang modes to expect, and their meaning:

- **Hard freeze with no log** = the GPU hang the games hit (Mode B), reproduced
  under control. Treat it as a *positive* result for the diagnostic (the GPU
  command/completion path is the fault), not a failed test.
- **`GPU_FAULT_PAGE_FAULT_ASYNC`** (the `0xa0d0c005` already seen in
  `docs/06-investigation-log.md:70-71`) = a GPU write to an address the driver
  did not consider mapped. Re-check the surface is registered/mapped with
  protection `0x33` before submission.
- **`sceAgcSuspendPoint` failing after a successful submit** still means work is
  in flight; resources must be retained, not released
  (`ps5-agc-gears` `src/ps5_agc_submit.c:20-27`).

---

## 7. What could not be determined from source alone

1. **This console, this build.** The receipts in §3.4/§3.5 are from other
   consoles. `hugodearaujo`'s is firmware 13.60 but not the console under test.
   The first run of §5 is the only thing that settles it for 192.168.8.170.
2. **Why the absolute-path + `RTLD_NOW` load hung** (`docs/DESEMPENHO_E_GPU.md:51-52`).
   Not isolated to path vs. binding mode; the working recipe is basename +
   `RTLD_LAZY`.
3. **Whether `sceSysmoduleLoadModuleInternal(0x80000094)` is required from a
   payload.** The title does it; the working payload receipt did not. Presumed
   already-resident in the loader context, unverified.
4. **Long-run stability from a payload.** Single submit and a compute shader are
   proven; the `gpu-soak`/`vram-soak` shape (thousands of submissions) from a
   payload has no receipt I could find. That is issue #8/#10's hardware gate,
   not something source can answer.
5. **The `sceAgcInit` ABI edge cases** (`sceAgcInit(version)` scalar vs.
   `sceAgcInit(&state, size)` pointer form, and what versions the 13.60 firmware
   accepts) are still being settled upstream (AnyPS5 #4808). This repo uses the
   pointer+size form, which both receipts confirm returns `0`.
