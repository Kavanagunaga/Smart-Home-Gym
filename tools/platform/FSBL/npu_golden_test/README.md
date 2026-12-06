# STM32N657 Neural-ART golden vector

This standalone secure RAM target runs the production 16-class INT8 model five times. It accepts one debugger write, checks its CRC32, and saves a copy in AXISRAM1. Each run restores that copy because the generated model reuses the input region for scratch and output. The UART result requires all five output vectors to be identical, top-1 to match ORT, and maximum per-class error versus ORT to be at most 6 LSB.

## Host build

From the firmware root:

```bash
make -C platform/FSBL/npu_golden_test -j8 verify
```

The ELF and map are in `platform/FSBL/npu_golden_test/build/`. All debugger-loaded sections are in AXISRAM2 from `0x34180400`. The model initializer is part of that image and is copied to its fixed AXISRAM1 address `0x340B8000` after the SRAM and security setup. The replay buffer, weight destination and stack are NOLOAD. The compiler reserves its activation banks from `0x34200000` through `0x343C0000`. `make verify` compares the ELF, map and compiler report, including the weight span, zero external allocations and the linked NPU IRQ.

To regenerate the two AI artifacts, start in the project root with the original take and ST Edge AI Core 4.1 on `PATH`.

```bash
cd ai
training/.venv/bin/python -B -m training.export_golden_vector

dryrun="$PWD/reports/training/prod_10p_16cls_stitched3ch_k6_ema_20261203/int8_dryrun"
onchip="$dryrun/onchip_sram"
stedgeai generate \
  -m "$dryrun/model_int8_qdq.onnx" --target stm32n6 \
  --st-neural-art "sram_only@$onchip/neural_art.json" \
  -o "$onchip/generated_c" --workspace "$(mktemp -d /tmp/n657-aton.XXXXXX)"
```

The reference is a validation window from `person_1/biceps_curl/20261128_120939_person_1_biceps_curl`, paired frame offset 128, with input CRC32 `7398E02D`. The expected top class is index 0, `biceps_curl`.

## Run on the NUCLEO-N657X0-Q

Set the existing development-boot jumper positions, JP1 **1–2** and JP2 **2–3**, and connect ST-LINK USB. Close any VS Code debug session or serial monitor using the board. From the firmware root, run:

```bash
make -C platform/FSBL/npu_golden_test -j8 run
```

The runner verifies the build, configures the ST-LINK VCP at 921600 baud, 8N1, and starts a local ST-LINK GDB server on an available port. It resets the board, loads the RAM ELF, initializes SP and PC, then waits at the input breakpoint. It injects the vector at `0x34200000` and compares all 321,984 bytes read back by the debugger before resuming. It streams UART to stdout and to `build/runs/<run>/uart.log`, with separate GDB and ST-LINK logs. It detaches after the final result and stops only the server it started.

Expect `[GOLDEN INPUT] CRC32 verified`, five `[GOLDEN RUN]` lines with `repeat_max_abs_diff=0`, matching top-1, and `max_abs_diff<=6`, and `[GOLDEN RESULT] PASS (5 runs)`. The command succeeds only when it sees all three. `dwt_ms` converts DWT cycles at the CPU clock. `wall_ms` is the separate SysTick elapsed time, including NPU waits.

Use `RUN_ARGS='--uart /dev/ttyACM0'` to override VCP auto-detection. Use `RUN_ARGS='--connect 61234'` if you already have an ST-LINK GDB server waiting for its first debugger connection. The runner leaves that server under your control. For other options, run `python3 -B platform/FSBL/npu_golden_test/run_golden.py --help`.

## Startup verification

Keep the linker's `.init` and `.fini` output sections separate. Grouping both in one wildcard interleaves the CRT entry and exit fragments by object file, so `_init` pushes two stack frames and pops one. `make verify` checks fragment order, the reset vector and stack, initialized data and BSS, and Thumb function pointers in the constructor arrays.
