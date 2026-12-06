# CN2 dual VL53L9CX Ethernet and live Neural-ART

This target uses the CN2 Ethernet dual 5 MHz SDR profile for both sensors. Both I3C kernels use 200 MHz PCLK1. Sensor A uses the long-wire profile and Sensor B uses the CN2 safe profile.

| Sensor | SDR SCL | `TIMINGR0` | `TIMINGR1` | `TIMINGR2` | AP_CLK |
|---|---:|---|---|---|---|
| A, Arduino / I3C1 | 5.000 MHz | `0x00591313` | `0x106500C6` | `0x00000000` | 12.5 MHz on PG2 / TIM14_CH1 |
| B, CN2 PH7/PH8 / I3C2 | 5.000 MHz | `0x00631313` | `0x103300C6` | `0x00000000` | 12.5 MHz on PA3 / TIM16_CH1 |

The build uses the profile's open-drain legacy and DAA timings during startup. Check the active SDR timing via the `[I3C1 TIMING]` and `[I3C2 TIMING]` UART lines marked `phase=sdr`. The ZF32 UDP stream runs from board `192.168.77.2:50001` to host `192.168.77.1:50000`. On-board inference runs independently of the UDP START lease.

## Build and replay

From the firmware root:

```bash
make -C platform/FSBL/npu_golden_test -j8 verify
make -C platform/FSBL/ranging_multi_i3c_cn2_npu -j8 verify
```

The ELF and map are under `build/cn2/safe-high-12500000-dual-sdr-5mhz/`. The live verifier cross-checks the SRAM-only compiler report, ELF and map, including the constructor layout and linker bounds used by the MPU. With access to the original recorded take, append `test` to compare the firmware's C preprocessing against the INT8 reference. The repository's top-level README gives an ONNX replay command for a fresh checkout.

## RAM-load and capture

Put the NUCLEO-N657X0-Q in development boot (JP1 1–2 and JP2 2–3), connect the ST-LINK USB, and close existing debug and serial sessions. Run:

```bash
make -C platform/FSBL/ranging_multi_i3c_cn2_npu -j8 run
```

The runner loads the ELF in SRAM, continues from startup, and logs the board's UART at 921600 8N1 to stdout and `build/runs/<run>/uart.log`. Use `RUN_ARGS='--uart /dev/ttyACM0'` to choose a VCP explicitly or `RUN_ARGS='--seconds 30'` for a timed capture. Stop logging with Ctrl-C. The board keeps running after GDB detaches.

Watch for `[NPU READY]`, both sensor frame counters, and `[NPU LIVE]`. The prediction line gives the smoothed class and confidence, inference duration, heap break and high-water mark, longest foreground NPU step, and dropped windows/queued frames. Start the normal Ethernet receiver to verify both streams and watch the existing UDP drop and service-gap counters at the same time.

### Rep counting

`reps=` reports the count for the active exercise in the current board run. Two matching smoothed predictions start or switch the exercise. Idle, standing, and static holds report zero reps. A classification interruption or loss of foreground discards a partial rep. A confirmed exercise switch or restarting the board run resets the count.

The firmware samples the stitched depth ring on each pair. It uses near returns beside the torso and vertical foreground position, with a six-frame motion check at the start of the excursion. The counter requires at least 100 mm of depth movement or 3 stitched rows, a debounced return to both rest bands, at least 350 ms from first threshold crossing to return, and at least 650 ms between counted reps. The first completed rep locks its axis and direction for the active exercise so the opposite excursion cannot count again.

`hold_s=` reports elapsed hold time for class 5 (`goblet_squat_hold`) and class 13 (`static_lunge_hold`). Quiet paired frames arm the timer. Leaving the pose band (75 mm or 2 stitched rows), losing foreground or pairing continuity, or a label interruption clears elapsed time. The dashboard displays seconds for those two classes.

`make -C platform/FSBL/ranging_multi_i3c_cn2_npu -j8 verify test` runs the layout verification, recorded preprocessing check, and synthetic rep tests. To inspect an existing recording, run `test_reps.py --recorded /path/to/frames.npz --label <class_id>` using a Python environment with NumPy. This diagnostic supplies a fixed class and prints the detected cycles.

## SRAM ownership

| Region | Reservation (end exclusive) | Size |
|---|---|---:|
| ETH packet/lwIP storage | `0x34064000–0x34082000` | 120 KiB |
| Stitched history | `0x34082000–0x340B8000` | 216 KiB |
| NPU weights | `0x340B8000–0x340CE000` | 88 KiB |
| ETH DMA descriptors | `0x340CE000–0x340D0000` | 8 KiB |
| Stack | `0x340D0000–0x34100000` | 192 KiB |
| ToF/newlib heap | `0x34108000–0x34180000` | 480 KiB |
| Firmware and weight initializer | `0x34180400–0x341E9D00` | 432,384 B |
| ToF full-frame float buffer pool | `0x341E9D00–0x34200000` | 90,880 B |
| Neural-ART activation banks | `0x34200000–0x343C0000` | 1792 KiB |

The heap capacity is a static reservation. Use `heap_peak` to measure actual usage on the rig. `heap_used` is the current newlib break, so it includes memory that newlib has acquired and retained for reuse. The vendor transform can also allocate ten full-frame float maps from its 90,720 B pool in upper AXISRAM2. Pool usage is separate from `heap_peak`.

The two Ethernet MPU regions pull their bounds from linker symbols. Fault diagnostics preserve the first reported violation from RISAF2 through RISAF6. The history stores valid clipped depths at 1/21 mm resolution, with a distinct invalid code. The NPU input is rebuilt from this history because inference reuses its input storage for scratch and output.
