<p align="left">
  <a href="README.zh.md"><img src="https://img.shields.io/badge/lang-%E4%B8%AD%E6%96%87-d73a4a?style=flat-square" alt="Chinese"></a>
</p>

<p align="center">
  <img src="https://github.com/Ai-Thinker-AiPi/.github/raw/main/profile/assets/logo-aipi-dark.png" alt="Ai-Thinker AiPi" width="420">
</p>

<h1 align="center">AiPi-MagicV1-RTOS</h1>

<p align="center"><em>Program code for AiPi-MagicV1 (Magic Box Gen 1)</em></p>

---

**Open product layer, closed kernel.** The source in this repository is MIT licensed. The AiPi-OS kernel is
not open source: it ships as a prebuilt static library plus its public headers under `libs/aipi-os/`, with no kernel
source and no reverse engineering. Responsibility split: [docs/integration.md](docs/integration.md).
Licence scopes: [LICENSE](LICENSE).

## 1. Overview

AiPi-MagicV1-RTOS is the program code that runs on AiPi-MagicV1. It is the product layer: it brings the BL618DG
board up, adapts FreeRTOS to the contracts declared by AiPi-OS, and implements the product features that sit on
top of the prebuilt kernel.

The workbench compiles a user description into platform-neutral bytecode, packs it into a run file and sends it to
the device. On the device this repository is responsible for:

1. Bringing the board up: clocks, pin muxing, power rails, and the panel and touch reset sequence.
2. Providing the 9 platform functions and the 31 OS interfaces the kernel calls into.
3. Receiving the run file over USB CDC and handing it to the kernel, then reading run state back.
4. Implementing the capabilities that execute on the local CPU, and the pages shown on the display.

The kernel decodes the run file into `axk_prog_t`, executes the instruction stream, resolves capability references
by the `(plugin_id, cap_id)` key, and sends plugin calls as protocol frames over the plugin bus (UART2).

This repository does not implement AI inference, machine vision or cloud-side algorithms, and it does not contain
the bytecode format or the virtual machine.

| Question | Owner |
|---|---|
| Bytecode format, virtual machine, capability model, run-file decoding | AiPi-OS (prebuilt `libaxk_core.a`) |
| Platform interface `g_axk_port` — 9 functions | this repository, `board/aipi-os/` |
| OS interface `g_axk_osal` — 31 interfaces | this repository, `board/aipi-os/`; FreeRTOS itself comes from `os/` |
| Peripheral drivers: UART, USB CDC, MIPI DSI, touch, I2C, SPI, WS2812 | this repository, `board/drivers/` (planned) |
| Entry point `main`, boot order, workbench link, local capabilities, UI pages | this repository, `app/` |

## 2. Architecture

```mermaid
flowchart TB
  app["app/ · entry, boot, workbench link, capabilities, UI"] --> axk
  axk["libs/aipi-os · AiPi-OS (prebuilt .a)"] --> contract
  contract["g_axk_osal (31 interfaces) · g_axk_port (9 functions)"] --> platform
  platform["board/aipi-os · platform adaptation (g_axk_port / g_axk_osal)"] --> board
  board["board/magicv1 · project board (BSP, pins, flash/PSRAM)"] --> sdk
  sdk["os/ · bouffalo_sdk: FreeRTOS, LHAL, BL618DG SoC"] --> hw
  hw["AiPi-MagicV1 hardware · BL618DG, MIPI panel, plugin bus"]
```

Diagram source: [docs/architecture.md](docs/architecture.md). The system is divided into five layers, and the
repository layout maps onto them one to one:

| Layer | Directory | Contents | Provided by |
|---|---|---|---|
| 5. Product features | `app/` | `main`, boot, workbench link, local capabilities, UI pages, wireless bring-up | this repository |
| 4. Kernel (binary) | `libs/aipi-os/` | Loader, bytecode VM, capability registry, protocol frames, diagnostics | prebuilt `.a` |
| 3. Platform adaptation | `board/aipi-os/` | `g_axk_port` + `g_axk_osal` on FreeRTOS; FreeRTOS itself is provided by `os/` | this repository |
| 2. Board layer | `board/magicv1/` | Project board (BSP, pins, flash/PSRAM); peripheral drivers later under `board/drivers/` | this repository |
| 1. SDK | `os/` | FreeRTOS, LHAL, BL618DG SoC drivers, board init | `bouffalo_sdk` submodule |

**Platform abstraction.** The kernel interacts with the platform through two interface tables and never includes a
vendor SDK header. Both tables are implemented in `board/aipi-os/`:

- `axk/platform/axk_port.h` declares 9 functions covering clock read and reset control, log output, channel
  transfer, and flash read and write.
- `axk/kernel/axk_osal.h` declares 31 interfaces covering task and time management, mutexes and semaphores, queues,
  timers, critical sections, and stack and watchdog checks.

**Board facts.** The main control is the Ai-M65S-01 module (BL618DG, 68 pins, built-in NOR Flash). The display is a
2.0-inch 460×460 AMOLED over MIPI DSI with touch on I²C1, the LED ring is WS2812, the plugin bus is UART2, the
workbench link is USB, and the debug console is UART0. Pin map and rail sequencing: [docs/board.md](docs/board.md).

**Target matrix.** One target is defined. The wireless stack runs on the NP core and is not touched here.

| Chip | Core | OS | Directories | Status |
|---|---|---|---|---|
| bl618dg | `ap` | FreeRTOS | `os/` `board/magicv1/` `board/aipi-os/` | Planned |
| bl618dg | `np` | FreeRTOS | `os/` only — wireless stack, no product code | Out of scope |

**Boot order.**

```
SDK board init (clock, heap, console)
  → product startup: power rails, pin muxing, panel and touch reset
  → read the run file (wait for download when absent) → decode into axk_prog_t
  → enumerate plugins (DISCOVER / DESCRIBE) → build the capability registry
  → create tasks → vTaskStartScheduler() (must be called on BL618; it does not return)
  → main loop
```

**Task split** on the light tier. T1 execution engine (high), T3 plugin link (medium-high), T2 compute (medium),
T4 workbench link (low), T5 diagnostics (low). Every task must yield; blocking calls always carry a timeout.

## 3. File structure

```
AiPi-MagicV1-RTOS/
├─ os/                    Bouffalo SDK submodule, pinned to v2.3.40
├─ libs/
│  └─ aipi-os/                AiPi-OS drop (proprietary): include/ lib/ VERSION
├─ board/
│  ├─ magicv1/            project board layer (copy of SDK bsp/board/bl618dgdk)
│  └─ aipi-os/            platform adaptation: g_axk_port, g_axk_osal
├─ app/
│  ├─ main.c              entry point
│  ├─ boot/               boot order, log backend, power-on self test
│  ├─ link/               workbench link over USB CDC: run file in, state out
│  ├─ capability/         capabilities that run on the local CPU
│  ├─ ui/                 interface pages, touch input, LED ring
│  └─ wireless/           Wi-Fi and BLE bring-up (optional)
├─ docs/                  architecture, modules, board, build, integration
├─ tools/                 flash, size report, release scripts
├─ CMakeLists.txt
├─ Makefile
├─ defconfig              project Kconfig defaults (board images, PSRAM)
└─ README.md / README.zh.md
```

The layout and the documents are in place; no module is implemented yet, and no directory carries a trailing `*`
(in this repository a trailing `*` marks an implemented module). `os/` and `libs/aipi-os/` are git submodules: the SDK
(`v2.3.40`) and the AiPi-OS artefact library (`aipi-os-beta-v0.0.12`), both filled by `git submodule update --init`.
Empty directories are tracked with `.gitkeep`.

## 4. Development

**Prerequisites.** The Bouffalo toolchain `riscv64-unknown-elf-` (GCC 14.3 with Picolibc), `make`, `python3`, and
the AiPi-OS drop. Setup detail: [docs/build.md](docs/build.md).

**Get the source and build.**

```bash
git clone git@github.com:Ai-Thinker-AiPi/AiPi-MagicV1-RTOS.git
cd AiPi-MagicV1-RTOS
git submodule update --init --depth 1        # SDK + AiPi-OS artifact submodules; shallow first

make CHIP=bl618dg BOARD=board/magicv1              # project board in board/magicv1/, CPU_ID defaults to ap
```

`CHIP` and `BOARD` must always be passed: the SDK defaults to `bl616dk` and does not warn. Output lands in
`build/build_out/`; `make size` reports the section sizes.

On Windows the checkout path must be plain ASCII: the SDK's bundled mingw `make` cannot launch cmake from a
non-ASCII path and stops at configure time with `make (e=2)`. WSL and Linux are unaffected. `python3` must also be
a real interpreter — the Microsoft Store stub exits silently and breaks flash-image generation.


**Flashing.**

*First install (put the OTA host on the board) — requires ISP mode:*

1. Hold **BOOT**, tap **RST** (or replug USB), then release BOOT.
2. Flash over the console UART:

```bash
make flash            # defaults: CHIP=bl618dg BOARD=board/magicv1 COMX=/dev/ttyUSB0 BAUDRATE=1500000
```

*Subsequent updates — **always** `make ota`, no BOOT, no ISP:*

```bash
make ota              # builds the default board, then upgrades over UART
make ota COUNT=50     # soak: 50 consecutive upgrades
```

`make ota` resets the board over RTS, sends the image, writes the **inactive** FW bank, verifies CRC32 by
read-back, flips the partition table and reboots into the new bank. Requirements: the running firmware
contains the OTA host (`app/boot/axk_boot_ota.c`), the serial port is exclusive (stop Seahi Serial monitoring
first), and `python3` + `pyserial` are installed. The green progress bar shows percentage, bytes and throughput.

**Kernel drop.** `libs/aipi-os/` is a git submodule of `https://github.com/Ai-Thinker-AiPi/AiPi-OS-Lib.git`, pinned to a release tag (currently `aipi-os-beta-v0.0.12`): prebuilt library, public headers, `VERSION` and `MANIFEST.json` arrive together.
One line in `CMakeLists.txt` puts it on the link line:

```cmake
sdk_add_static_library(libs/aipi-os/lib/libaxk_core.a)
```

Upgrade and red lines: [docs/integration.md](docs/integration.md).

**Coding standard.** Identifiers use the `axk` prefix, indentation is 4 spaces, braces follow K&R, and lines do not
exceed 120 columns. Every function carries a Doxygen comment; comments are written in Chinese. Return codes are
`int32_t` with values `AXK_OK` or `AXK_ERROR`. Dynamic allocation is not permitted on the light tier. Interrupt
service routines must complete within 50 microseconds and must not parse frames.

**Milestones.**

| Stage | Scope | Status |
|---|---|---|
| V1a | SDK submodule, board port (`g_axk_port`), platform adaptation (`g_axk_osal`, source package), plugin bus UART, boot banner | Build verified, banner done; platform package and drivers not started |
| V1b | MIPI DSI panel and touch, USB CDC workbench link, WS2812 ring, I2C accelerometer, end-to-end run file execution | Not started |
| V2 | Wi-Fi and BLE, OTA, multi-plugin orchestration | Not started |

**Dependency pinning.**

| Dependency | Pinned to | Where |
|---|---|---|
| Bouffalo SDK | `v2.3.40` (`a1ff6ad`) | `.gitmodules` + `os/` gitlink |
| AiPi-OS | release tag + commit | `libs/aipi-os/VERSION` |
| Toolchain | GCC 14.3 | SDK `docs/` |

**Related documents.**

- Technical baseline, OS-layer design and pin map: internal design documents (Chinese), kept outside this repository
- Kernel repository: `Ai-Thinker-AiPi/AiPi-OS` (private, binary delivery only)
- **Porting guide** (artifact repo): [English](https://github.com/Ai-Thinker-AiPi/AiPi-OS-Lib/blob/main/docs/porting.md) ·
  [中文](https://github.com/Ai-Thinker-AiPi/AiPi-OS-Lib/blob/main/docs/porting.zh.md) — the two contract tables,
  implementation rules, header lookup and the acceptance checklist. The same files ship inside the artifact
  (`libs/aipi-os/docs/`) from `beta-v0.0.4` onwards.

## 5. Licence

| Scope | Licence |
|---|---|
| This repository (`app/`, `board/`, `docs/`, build files) | MIT, see [LICENSE](LICENSE) |
| `os/` — Bouffalo SDK | Apache License 2.0, from upstream |
| `libs/aipi-os/` — AiPi-OS | Proprietary, all rights reserved; binary plus headers, no source |
