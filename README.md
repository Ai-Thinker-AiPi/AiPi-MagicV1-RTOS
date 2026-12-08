<p align="left">
  <a href="README.zh.md"><img src="https://img.shields.io/badge/lang-%E4%B8%AD%E6%96%87-d73a4a?style=flat-square" alt="中文"></a>
</p>

<p align="center">
  <img src="https://github.com/Ai-Thinker-AiPi/.github/raw/main/profile/assets/logo-aipi-dark.png" alt="Ai-Thinker AiPi" width="420">
</p>

<h1 align="center">AiPi-MagicV1-RTOS</h1>

<p align="center"><em>Program code for AiPi-MagicV1 (Magic Box Gen 1)</em></p>

---

**Open product layer, closed kernel.** The source in this repository is MIT licensed. The AiPi-OS kernel is
not open source: it ships as a prebuilt static library plus its public headers under `libs/axk/`, with no kernel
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
| Platform interface `g_axk_port` — 9 functions | this repository, `board/bl618/port/` |
| OS interface `g_axk_osal` — 31 interfaces | this repository, `osal/freertos/` |
| Peripheral drivers: UART, USB CDC, MIPI DSI, touch, I2C, SPI, WS2812 | this repository, `board/bl618/drivers/` |
| Entry point `main`, boot order, workbench link, local capabilities, UI pages | this repository, `app/` |

## 2. Architecture

```mermaid
flowchart TB
  app["app/ · entry, boot, workbench link, capabilities, UI"] --> axk
  axk["libs/axk · AiPi-OS (prebuilt .a)"] --> contract
  contract["g_axk_osal (31 interfaces) · g_axk_port (9 functions)"] --> osal
  osal["osal/freertos · FreeRTOS adaptation"] --> board
  board["board/bl618 · port, BSP, drivers"] --> sdk
  sdk["os/ · bouffalo_sdk: FreeRTOS, LHAL, BL618DG SoC"] --> hw
  hw["AiPi-MagicV1 hardware · BL618DG, MIPI panel, plugin bus"]
```

Diagram source: [docs/architecture.md](docs/architecture.md). The system is divided into five layers, and the
repository layout maps onto them one to one:

| Layer | Directory | Contents | Provided by |
|---|---|---|---|
| 5. Product features | `app/` | `main`, boot, workbench link, local capabilities, UI pages, wireless bring-up | this repository |
| 4. Kernel (binary) | `libs/axk/` | Loader, bytecode VM, capability registry, protocol frames, diagnostics | prebuilt `.a` |
| 3. OS adaptation | `osal/freertos/` | `g_axk_osal`: task, time, mutex, semaphore, queue, timer, critical section | this repository |
| 2. Board port | `board/bl618/` | `g_axk_port`, BSP, peripheral drivers | this repository |
| 1. SDK | `os/` | FreeRTOS, LHAL, BL618DG SoC drivers, board init | `bouffalo_sdk` submodule |

**Platform abstraction.** The kernel interacts with the platform through two interface tables and never includes a
vendor SDK header. This repository implements both:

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
| bl618dg | `ap` | FreeRTOS | `os/` `board/bl618/` `osal/freertos/` | Planned |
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
│  └─ axk/                AiPi-OS drop (proprietary): include/ lib/ VERSION
├─ board/
│  └─ bl618/              BL618DG board port
│     ├─ port/            g_axk_port: clock reset log channel flash
│     ├─ bsp/             pin muxing, power rails, panel power sequence
│     └─ drivers/         uart usb_cdc dsi touch i2c spi ws2812
├─ osal/
│  └─ freertos/           g_axk_osal on FreeRTOS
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
└─ README.md / README.zh.md
```

The layout and the documents are in place; no module is implemented yet, and no directory carries a trailing `*`
(in this repository a trailing `*` marks an implemented module). Two paths stay empty in this state: `os/` holds the
SDK submodule and fills in after `git submodule update --init`, and `libs/axk/{include,lib}` waits for the first
kernel drop. Empty directories are tracked with `.gitkeep`.

## 4. Development

**Prerequisites.** The Bouffalo toolchain `riscv64-unknown-elf-` (GCC 14.3 with Picolibc), `make`, `python3`, and
the AiPi-OS drop. Setup detail: [docs/build.md](docs/build.md).

**Get the source and build.**

```bash
git clone git@github.com:Ai-Thinker-AiPi/AiPi-MagicV1-RTOS.git
cd AiPi-MagicV1-RTOS
git submodule update --init --depth 1        # SDK is large; shallow first

make CHIP=bl618dg BOARD=bl618dgdk            # AP core, CPU_ID defaults to ap
make flash CHIP=bl618dg BOARD=bl618dgdk COMX=COM5
```

`CHIP` and `BOARD` must always be passed: the SDK defaults to `bl616dk` and does not warn. Output lands in
`build/build_out/`; `make size` reports the section sizes.

On Windows the checkout path must be plain ASCII: the SDK's bundled mingw `make` cannot launch cmake from a
non-ASCII path and stops at configure time with `make (e=2)`. WSL and Linux are unaffected. `python3` must also be
a real interpreter — the Microsoft Store stub exits silently and breaks flash-image generation.

**Kernel drop.** `libs/axk/` carries the prebuilt library, its public headers and `VERSION`, committed as one unit.
One line in `CMakeLists.txt` puts it on the link line:

```cmake
sdk_add_static_library(libs/axk/lib/libaxk_core.a)
```

Upgrade and red lines: [docs/integration.md](docs/integration.md).

**Coding standard.** Identifiers use the `axk` prefix, indentation is 4 spaces, braces follow K&R, and lines do not
exceed 120 columns. Every function carries a Doxygen comment; comments are written in Chinese. Return codes are
`int32_t` with values `AXK_OK` or `AXK_ERROR`. Dynamic allocation is not permitted on the light tier. Interrupt
service routines must complete within 50 microseconds and must not parse frames.

**Milestones.**

| Stage | Scope | Status |
|---|---|---|
| V1a | SDK submodule, board port (`g_axk_port`), FreeRTOS adaptation (`g_axk_osal`), plugin bus UART, boot banner | Build verified, banner done; ports and drivers not started |
| V1b | MIPI DSI panel and touch, USB CDC workbench link, WS2812 ring, I2C accelerometer, end-to-end run file execution | Not started |
| V2 | Wi-Fi and BLE, OTA, multi-plugin orchestration | Not started |

**Dependency pinning.**

| Dependency | Pinned to | Where |
|---|---|---|
| Bouffalo SDK | `v2.3.40` (`a1ff6ad`) | `.gitmodules` + `os/` gitlink |
| AiPi-OS | release tag + commit | `libs/axk/VERSION` |
| Toolchain | GCC 14.3 | SDK `docs/` |

**Related documents.**

- Technical baseline: `下一代开源硬件/03_技术架构/03-1_定稿/逻辑执行器_技术架构_统一定稿_v1.0.md`
- OS layer design: `下一代开源硬件/03_技术架构/03-1_定稿/逻辑执行器_OS架构规划_v1.0.md`
- Pin map: `下一代开源硬件/06_工程资产/AiPi-MagicV1_Core_GPIO分配表_v1.0.md`
- Kernel repository: `Ai-Thinker-AiPi/AiPi-OS` (private, binary delivery only)
- Development plan: [docs/dev-plan.md](docs/dev-plan.md) — core `.a` delivery plus platform-source release; baseline: [docs/baseline.md](docs/baseline.md); acceptance template: [docs/acceptance.md](docs/acceptance.md)

## 5. Licence

| Scope | Licence |
|---|---|
| This repository (`app/`, `board/`, `osal/`, `docs/`, build files) | MIT, see [LICENSE](LICENSE) |
| `os/` — Bouffalo SDK | Apache License 2.0, from upstream |
| `libs/axk/` — AiPi-OS | Proprietary, all rights reserved; binary plus headers, no source |
