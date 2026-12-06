# Gym Station

Two VL53L9CX time-of-flight sensors capture the upper and lower body. The NUCLEO-N657X0-Q streams depth over Ethernet and runs a 16-class INT8 exercise classifier on the STM32N657 Neural-ART accelerator. The local Capture Web dashboard shows depth, PC ONNX predictions, and the board's UART predictions. It can also save labeled takes locally.

## PC-only mode

Clone the repository and open a terminal at its root. Use Python 3.10–3.13 with CPU ONNX Runtime wheels for your platform.

```bash
git clone https://github.com/OWNER/gym-station.git
cd gym-station
python3 -m venv .venv
source .venv/bin/activate
python -m pip install -r requirements.txt
cd ai
python -m capture_web.verify_golden
python -m capture_web.server --mock --inference --provider cpu
```

On Windows PowerShell, create and activate the environment with `py -3.12 -m venv .venv` and `.\.venv\Scripts\Activate.ps1` in place of the two POSIX venv commands. You can also use `.venv\Scripts\python.exe` directly from the project root.

Open [http://127.0.0.1:8000/](http://127.0.0.1:8000/). The view uses generated depth frames in mock mode. The independent golden-vector command checks CRC32 `7398E02D`, the shipped QDQ ONNX model, and the expected top-1 class `biceps_curl`. It needs neither a dataset nor a board.

A fresh checkout uses the shipped production model and matching manifest. An existing workstation with both the older FP32 model and its generated manifest still defaults to that pair. To select the production pair explicitly from `ai/`:

```bash
python -m capture_web.server --inference --provider auto --model reports/training/prod_10p_16cls_stitched3ch_k6_ema_20261203/int8_dryrun/model_int8_qdq.onnx --manifest reports/training/prod_10p_16cls_stitched3ch_k6_ema_20261203/manifest_snapshot.json
```

Add `--mock` for generated depth. Saved takes go under `ai/datasets/`; use `--dataset-root` to choose a separate folder. Capture Web has no Node.js build step.

## Full hardware mode

Use a **NUCLEO-N657X0-Q** with two VL53L9CX sensors. Stage 2 uses 5 MHz SDR on both buses and separate 12.5 MHz AP clocks. Verify the signal wiring and shared ground before powering on. [Stage 2 firmware](tools/STSW-IMG054/vl53l9-nucleo-n657-fmw-1.1.1/platform/FSBL/ranging_multi_i3c_cn2_npu/README.md)

| Signal | A, upper body, Arduino / I3C1 | B, lower body, CN2 / I3C2 |
| --- | --- | --- |
| SCL / SDA | PH9 / PC1 | PH7 / PH8 |
| XSHUT | PD8 | PD0 |
| FRAME_READY / INTR | PD9 | PE0 |
| SYNC_IN | PA2 | PD5 |
| AP_CLK | PG2, TIM14_CH1 | PA3, TIM16_CH1 |

1. Install [STM32CubeCLT](https://www.st.com/en/development-tools/stm32cubeclt.html) for Arm GNU GCC/GDB, ST-LINK GDB server, and CubeProgrammer. Use GNU Make and a POSIX shell for firmware builds. On Windows, use MSYS2 Bash with native Windows Python and the Windows ST tools. Use paths without spaces for the checkout and the ST Edge AI runtime in these Makefiles.
2. Install the STM32 target component of [ST Edge AI Core **4.1**](https://www.st.com/en/development-tools/stedgeai-core.html). Both builds link the installed Neural-ART runtime, including `NetworkRuntime1210_CM55_GCC.a`, even when using the included generated C. Set `STEDGEAI_ROOT` to the install root containing `Middlewares/ST/AI`. If regenerating, put the matching `stedgeai` executable on `PATH` and check `stedgeai --version`. Use a supported Linux, Windows, or Apple Silicon host for this toolchain. [ST environment guide](https://dev.st.com/edge-ai-docs/st-edge-ai-core/4.1.0/en/docs/user-manual/core-setting-environment.html)
3. Set **JP1 1–2 and JP2 2–3** for development boot and connect ST-LINK USB. Close any other probe or serial session. Set the PC Ethernet adapter to **192.168.77.1/24**, with no gateway on this dedicated link. The board uses **192.168.77.2** and sends depth UDP from port 50001 to port 50000.
4. Launch the board targets from the firmware root below. Run Stage 1 first if checking the NPU. Run Stage 2 to stream depth and predictions. Each target loads its ELF into SRAM through ST-LINK and logs UART at 921600 8N1.

```bash
cd tools/STSW-IMG054/vl53l9-nucleo-n657-fmw-1.1.1
make -C platform/FSBL/npu_golden_test -j8 run
make -C platform/FSBL/ranging_multi_i3c_cn2_npu -j8 run
```

The two commands are separate sessions. Stop the previous session before starting the next. In a second terminal, activate the project venv, change to `ai/`, and run `python -m capture_web.server --inference --provider auto`. Open the same dashboard URL. The on-board card follows Stage 2's newest UART log and marks it stale after three seconds without a prediction.

| Override | Use |
| --- | --- |
| `ARM_GCC_BIN` | Directory with the `arm-none-eabi-*` tools, if they are outside `PATH` or the default STM32Cube bundles |
| `STM32CUBE_BUNDLES` | STM32Cube bundle root. Defaults to the standard home-directory location used by the existing workstation |
| `ARM_GDB`, `STLINK_GDBSERVER`, `STM32_PROGRAMMER_BIN` | GDB executable, ST-LINK GDB server executable, and CubeProgrammer bin directory for separate installs |
| `STLINK_UART`, `RUN_ARGS='--uart COM10'` | Select a VCP explicitly. Linux and macOS device paths are also accepted |
| `PYTHON=python` | Select the active venv interpreter for either Makefile when `python3` resolves elsewhere |
| `NPU_UART_LOG`, `--npu-uart-log` | Pin the dashboard to a specific UART log |

## Verification and repository contents

From `ai/`, run `PYTHONPATH=.:capture_web python -B -m unittest discover -s capture_web/tests` in a POSIX shell. In PowerShell set `$env:PYTHONPATH = ".;capture_web"` before running the same Python command.

Both firmware targets have a `verify` Make target for build and SRAM layout checks. Stage 2's `test` target also replays the original private take when present. Use `RAW_SESSIONS_ROOT` if it lives outside the default dataset directory. The PC-only golden-vector check uses the included vector instead.

- The versioned firmware source tree includes three distinct targets under `platform/FSBL/`: the baseline Ethernet viewer, Stage 1 `npu_golden_test`, and Stage 2 `ranging_multi_i3c_cn2_npu`.
- The ST Edge AI installer, extracted runtime, local CubeMX project, raw sessions, window arrays, training checkpoints, ELF outputs, and local logs are ignored by Git. The production ONNX model, metadata, SRAM-generated C, compiler layout report, and golden vector are included.
- The firmware source retains its [STSW-IMG054 license notices](tools/STSW-IMG054/vl53l9-nucleo-n657-fmw-1.1.1/LICENSE.md), including the ST sensor-use terms in the applicable components. The generated C retains its [ST license](ai/reports/training/prod_10p_16cls_stitched3ch_k6_ema_20261203/int8_dryrun/onchip_sram/generated_c/LICENSE.txt). The public checkout uses these component-specific terms. Check the original supplier terms before redistributing its components. [STSW-IMG054 product page](https://www.st.com/en/embedded-software/stsw-img054.html)
