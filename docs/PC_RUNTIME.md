# x64 desktop runtime

This is a multi-module development harness, not a game compatibility list. Use trusted test binaries. The guest and shader loader are not security sandboxes.

## Windows launcher

Extract the entire Windows artifact into a writable folder. Double-click `peanuts_player_win32.exe`. Choose **Open Folder** for an extracted game or **Settings → Import prod.keys** and **Open Game** for a base dump. Use only your own dumps and keys. Firmware ZIP import stores a local archive for setup; this does not boot Horizon firmware. Keep `PeanutsData` private: it contains local keys, import paths, library history and traces.

Drop a game onto the window to launch with a full trace. **Play** saves a compact boot report, while **Trace Boot** records detailed events. Strict mode resets on every startup. **Esc** returns from guest execution to the launcher. Playback settings override profile defaults; scale controls the presentation window, not the guest's internal framebuffer. ImGui draws into an SDL RGBA surface presented through the same Vulkan swapchain as guest frames. Shader modules load on demand, not in a speculative precompile pass.

CI builds the C importer using MSYS2 UCRT64 GCC (Winpthreads), independently of the MSVC/ClangCL player. To include it locally, build `nximport`, `nximport_cli`, `direct_test` from `dm/peanuts/import` as in `pc.yml` and pass `-DPC_NXIMPORT_DIR=<absolute build path>` to desktop CMake. Windows builds need Python development headers for the optional pack-worker accelerator and Internet access for pinned Dear ImGui sources. CI exercises the staged importer, Yaz0 decoder and a synthetic drop-to-blocker session.

## Build and verify

From a VS 2022 developer shell with `VCPKG_ROOT` pointing to a bootstrapped vcpkg:

```powershell
cmake -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
.\build\Release\peanuts_player_win32.exe --game C:\dumps\exefs --headless
.\build\Release\peanuts_player_win32.exe --game C:\dumps\exefs
```

Omit arguments to launch the library. Input bits 0–3 use Z/X/A/S or the controller face buttons. Bits 12–15 use Left/Up/Right/Down or the D-pad.

On Linux x86-64, CMake builds the CPU and test harness with LZ4; finding the Vulkan loader also enables the presenter and requires zstd. Set `-DPC_VULKAN=/absolute/path/to/libvulkan.so.1` for a non-system loader. Select a headless-capable ICD with `VK_ICD_FILENAMES` if needed. Run `cmake --build build` and `ctest --test-dir build --output-on-failure`. `runtime_vulkan` returns skip code 77 if the headless extension/driver is unavailable. It is a real swapchain test, not a Windows surface test.

## Multi-module execution

`--game` searches an extracted directory (or its `exefs` child) for `rtld`, `main`, `subsdk0` through `subsdk9`, and `sdk`, with optional `.nso` suffixes. `main` is required. On Windows, NSP/XCI/NSZ/XCZ input uses the bundled `nximport_cli.exe` next to the player, with the importer’s normal local configuration. The player runs `probe` then `exefs` and reads `nsp-direct.tsv`. ExeFS extraction is separate from the read-only RomFS mount described below. Linux test builds have `pc_headless --game <directory>` for extracted modules. Headless execution ends after 100,000 blocks or an earlier guest exit/fault. The frame counter is not a renderer.

Run from the repository root for `dm/games/<id>/game.tsv`. A 16-hex-digit directory name, `title_id.txt`, or the import manifest selects the profile. Windows builds require Python 3.12+ at build time to embed native profile defaults via `dm/peanuts/profile/gen_runtime_profile.py`. The desktop subset includes name, operation mode, FPS limit, app pool, reservation, alias and stack ranges. Code mod directories select the mod memory variant. Passing an ID looks up `PeanutsData/imports/<ID>`; it cannot supply missing game files. The player loads module-specific `<name>.pchtxt` and `<name>.fps.pchtxt` overlays, not arbitrary Python profile rules. `hle.tsv` in ExeFS can override SDK symbols with whitespace-separated `symbol numeric-service-index decimal-command` rows (indices follow `Service` in `abi_bridge_x64.h`). Built-in hooks cover selected operating environment, clock and account exports. The linker resolves MOD0 dynamic symbols and applies RELA/PLT and packed RELR records. It does not provide a complete SDK or constructor/TLS loader.

The player reserves 39 guest address bits with 4 KiB software page permissions, an unmapped stack boundary, and separate host RX blocks. Guest page changes and writable aliases invalidate the cache conservatively at native block boundaries. Guest code must be in the dispatcher's linked range; arbitrary new JIT regions are not dispatched. The snapshot-only path below is still used by the legacy positional module mode.

`linked_runtime_vulkan` builds two synthetic NSOs, checks cross-module relocations and executable alias invalidation, then executes guest SVC instructions to deliver CMIF requests, parse a linear-target GPFIFO packet and present pixels via a headless Vulkan surface. This exercises a limited command set, not retail GPU command streams. `linked_runtime_test` exercises the same logic without requiring a GPU. IPC supports a subset of CMIF/TIPC, service handles and domains. It is not a complete implementation of each service's object or command protocol.

## Named filesystem and binary patches (`--game`)

The linker intercepts selected `nn::fs` SDK exports from `dm/host/hle_fs.c`, including MountRom, OpenFile, ReadFile, GetEntryType and directory enumeration. This is not the full `fsp-srv` IPC protocol. `rom:/` is read-only. For a recognized title, named `save:/` operations use `PeanutsData/saves/<TITLEID>/`; legacy numeric test commands still use their original folders.

- Place extracted assets in `romfs/` next to `exefs/`, or use a validated DMROMFS1 image named `romfs.img` or `romfs.bin`. A raw Nintendo RomFS image is **not** a DMROMFS1 file.
- Direct imports use the `base` and `update` paths in `nsp-direct.tsv` and the existing `nximport_romfs_*` C API. Windows CI stages `libnximport.dll` beside the player (`libnximport.so` on Linux). Configure the importer locally; the direct library reads `DM_NX_KEYS`, while the standalone CLI uses `NX_KEYS`. Game data and keys are never bundled. Missing required providers fail startup.
- Named reads search `PeanutsData/mods/<TITLEID>/romfs/` first, then the selected version's extracted assets, then base assets and the importer view. Enumeration merges entries by name. Guest traversal, absolute paths, writes through ROM handles, and symlink components are rejected.
- Install binary overlays as `exefs/<build-id>.ips[32]` or `exefs_patches/<mod>/<build-id>.ips[32]` under the game or its title-specific mod directory. The build ID is the first 8 bytes in hex, or the full hex ID with optional trailing zero bytes removed. Matching is case insensitive. Game patches precede user patches; paths are sorted within each root. Later overlapping records win with a diagnostic.
- IPS offsets include the NSO's 0x100-byte header. The loader skips protected header bytes and patches the decompressed memory-offset image, not the on-disk stream. Out-of-range writes (including BSS), malformed records and zero-length RLE are rejected. Text and FPS overlays follow IPS, before relocation and AOT compilation. Do not apply these overlays again to a pre-rewritten positional binary.

### Verification

The `Windows desktop` workflow runs on push, pull request and manual dispatch. A new workflow must be on the default branch before GitHub exposes manual dispatch. MSVC and Clang-CL run native `VirtualQuery` and first-chance exception tests in addition to the portable tests. The handler records only access violations in the current guest reservation and returns `EXCEPTION_CONTINUE_SEARCH`.

To enable the optional Linux direct-import parity tests, with the zlib development package available:

```sh
cmake -S dm/peanuts/import -B build/importer
cmake --build build/importer --target nximport direct_test
cmake -B build -DPC_IMPORT_BUILD="$PWD/build/importer"
cmake --build build
ctest --test-dir build --output-on-failure
```

This uses synthetic fixtures under the build directory, not a retail title.

## Boot diagnostics

```powershell
.\peanuts_player_win32.exe --game D:\imports\example --headless --trace-boot --trace-output strict.json
.\peanuts_player_win32.exe --game D:\imports\example --headless --allow-stub-ipc --trace-output diagnostic.json
```

`pc_headless` accepts the same tracing options for extracted games. `--trace-boot` defaults to `boot-trace.json`. Use a fresh output path; existing output is overwritten. Treat traces as private: they include IPC payloads and local paths. `--stop-on-first-unsupported` is the default. Diagnostic mode only answers bufferless, non-domain CMIF type 4 command 2 on `apm` and `set:sys` with a zero reply. This is an explicitly synthetic result counted as missing and stubbed, not a service implementation. Other unsupported requests still stop.

`block` records the first visit to each PC; all visits count toward `blocks`. `nvn_present_call` observes resolved `nvnQueuePresentTexture` or `nvnWindowPresentTexture` entry points without emulating a successful return. `events` are serialized in observation order with monotonic nanoseconds, sequence, host thread and guest TLS/PC when executing. SVC/HLE entry and return are separate events so nested IPC and GPU work retain order. The summary counts dispatched blocks (including the terminating block), requests, created shader modules and successful VI callbacks. Guest stacks use PC, LR and bounded frame-pointer unwinding; optimized code can omit frames. Trace output closes after worker shutdown. The GPU trace describes only the existing channel and presenter: `vi_present` is a frame callback, not proof of a native NVN draw or display scanout. `dmsh_vk` counts cache misses creating modules from existing SPIR-V, not runtime shader translation.

## Single-module execution contract

Each dispatcher snapshots one immutable text range after overlays. It compiles the entry and explicitly supplied exports, then fills missing blocks on first execution. Static edges hold addresses of stable per-PC slots; indirect edges bounds-check the guest PC before indexing. Both tail-jump without growing the stack. An instruction fault exits at its guest PC. A block budget makes infinite loops yield. Guest workers have separate dispatchers and share memory. Rebuild dispatchers after changing executable text; self-modifying code is unsupported.

The Windows harness uses 256 MiB at guest address `0x100000000` with a 2 MiB stack reservation. It accepts NSO0 (raw/LZ4), NRO0, KIP1 (raw/backwards BLZ), and already rewritten images. These are segment loaders, not an SDK dynamic linker. No automatic multi-module relocations, ZBIC, or complete ARM host-stub translation. `main.patched.bin` uses `main.fixups.tsv` (`TEXT_END`) and `main.gates.tsv` (SVC sites). Run the existing profile rewriter first; the harness does not independently select or validate per-game patch tables.

Append `.pchtxt` and then `.fps.pchtxt` to the module filename for overlay files. Supported syntax: `@nsobid` for modules carrying a build ID, `@flag offset_shift`, `@enabled`, `@disabled`, `@stop`, and hexadecimal offset/byte pairs. Append `.imports` to the module filename to provide one record per line. Numbers including FPS are hexadecimal. Example:

```text
0 entry
40 export
60 fs 1
68 hid 0
70 nvdrv 0
78 vi 0
3c fps
```

`text` specifies raw text length. `fps` enables the existing host pacing schedule. Other named rows install thunks at module-relative offsets. Calls return to X30. The compact register protocol below is **not** Horizon IPC or the full Nintendo SDK ABI.

| Import | Register contract |
| --- | --- |
| fs 0/1/2/3 | Mount check / read ROM / read save / write save. X0 buffer, X1 length, X2 numeric filename under `PeanutsData/romfs` or `save`. |
| hid 0, am 0 | Return input mask or running flag in X0. |
| nvdrv 0 | Copy linear RGBA8 from X0, width X1, height X2. |
| nvdrv 1 | Load shader key X0, variant X1 from adjacent `dmsh_vk.lib`. The native `vka_shlib` reader validates the library and unpacks SPIR-V. Modules are cached per device by entry hash and variant across library reloads. |
| vi 0 | Queue the latest framebuffer for display. The presenter scales and swizzles to the swapchain format, transfers and presents. It does not replay Maxwell/NVN draw streams or build a persistent graphics pipeline cache. |
| audio 0 | X0/X1 buffer/bytes in the default WASAPI endpoint's mix format; no guest codec or sample-rate conversion. |
| socket 0/1 | Send/receive X0/X1 buffer/bytes via nonblocking loopback UDP. Opt in with two decimal ports (local, peer) in `PeanutsData/local.ports`. No Peanuts Local discovery or online service protocol. |

SVC coverage includes heap selection, thread create/start/exit, sleep, ticks, paired event handles, multi-object event/thread waits, basic mutex arbitration and selected memory and IPC calls. No full kernel scheduler or address-space permission model. The synthetic tests do not establish retail game compatibility.
