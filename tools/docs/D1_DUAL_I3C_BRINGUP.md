# D1 bring-up with two I3C controllers

This build applies the two-controller wiring in AN6304 Rev 2 §6.3.2, Figure 12. Sensor A uses I3C1 and Sensor B uses I3C2. Both receive the same TIM14 application clock. D1 brings up the selected sensors, reads calibration, verifies each DMA path with a four-byte model-ID read and checks standby. SYNC_IN stays open during this test. [ST AN6304 Rev 2](https://www.st.com/resource/en/application_note/an6304-connecting-multiple-vl53l9cx-devices-on-a-single-host-stmicroelectronics.pdf#page=13)

## Wiring

| Signal | Sensor A NUCLEO connection | Sensor B NUCLEO connection | STEVAL J2 |
| --- | --- | --- | --- |
| Ground | CN5/6, common return | CN5/7, common return | 1 |
| SDA | PC1 AF7, Arduino D14, CN14/9 | PH8 AF2, Morpho CN2/29 | 2 |
| SCL | PH9 AF7, Arduino D15, CN14/10 | PH7 AF2, Morpho CN2/30 | 3 |
| AP_CLK | PG2 AF11 TIM14_CH1, Arduino D11, CN14/4 | Same PG2 source | 4 |
| XSHUT | PD8, Arduino D1, CN13/2 | PD0, Arduino D2, CN13/3 | 5 |
| INTR | PD9 EXTI9, Arduino D0, CN13/1 | PE0 EXTI0, Arduino D4, CN13/5 | 6 |
| SYNC_IN | Open | Open | 7 |
| Power | Qualified regulated 3.3 V | Same supply and return | 8 |

CN2 is a Morpho footprint that ships unsoldered by default. Verify CN2 orientation and use a secure connection to pads 29 and 30. CN15/5 (PC1) and CN15/3 (PH9) also expose the A bus if using Morpho access. Keep SDA and SCL independent between boards. Set each STEVAL J3 to 1–2 for 3.3 V host I/O. If using an external 3.3 V supply, connect its return to the NUCLEO ground and leave the NUCLEO's 3.3 V output separate from the external output. For physically single-sensor testing, disconnect the unused board's signal leads before removing its power. [STM32N657 AF table, port H](https://www.st.com/resource/en/datasheet/stm32n657x0.pdf#page=121) · [UM3417, Arduino and Morpho pin tables](https://www.st.com/resource/en/user_manual/um3417-stm32n6-nucleo144-board-mb1940-stmicroelectronics.pdf#page=30) · [STEVAL schematic, J2 and translators](https://www.st.com/resource/en/schematic_pack/steval-vl53l9-schematic.pdf#page=2)

## Source audit and build scope

- The installed ST `ranging_multi_i3c` app gates static address programming on `CONF_SHARED_I3C_BUS`. Its camera and Arduino descriptors already use separate controller handles, with the camera on I3C2 and Arduino on I3C1. The original D1 routes both descriptors to I3C1, removes I3C2 startup and DMA setup and runs one ENTDAA transaction for the selected mask. This variant preserves the volatile 0x2A/instance 1 and 0x2B/instance 2 programming and readback checks so the original D1 addresses and validation gates are comparable. Each selected bus gets its own reset-isolation probes, DAA session and SDR transition. The code verifies the expected instance and responder count on that bus, then verifies identity after assigning its dynamic address. [ST reference setup](../app/ranging_multi_i3c/vl53l9_app.c#L67) · [ST descriptors](../interface/vl53l9/vl53l9_device_conf.c#L25) · [D1 bring-up](../platform/FSBL/dual_d1/Src/d1_control.c)
- The existing I3C2 MSP selects PCLK1 and muxes PB11/PB10. The build-local MSP moves the AF2 init and deinit to PH8/PH7. SPI5 shares those pads as an alternate function and has no initializer in this build. The move avoids the camera and USB-PD route on PB11/PB10. The generated main applies secure GPIO attributes to PH7/PH8. Both controllers use nominal 200 MHz PCLK1 and the same D1 timing profiles, 1 MHz for legacy and DAA and 12.5 MHz for SDR. PG2 still starts its 12.5 MHz PWM before either XSHUT is released. [Generated MSP](../platform/FSBL/ranging_multi_i3c_d1_dual_i3c/generated/msp.c#L299) · [Generated main](../platform/FSBL/ranging_multi_i3c_d1_dual_i3c/generated/main.c#L475) · [Board connector audit](D1_WIRING_AUDIT.md#controller-choice)
- The installed I3C2 MSP sets TX and control DMA to peripheral-to-memory. The build-local MSP corrects those directions to memory-to-peripheral. I3C1 uses GPDMA1 channels 5/4/3 for TX/RX/control. I3C2 uses channels 2/1/0 in the same order. The two RX channels use peripheral-to-memory. Generated startup enables secure attributes for channels 0–5. Existing GPDMA and I3C event/error handlers dispatch to the corresponding handles. The transport uses independent per-controller storage, and the completion event is keyed by controller instance. D1's bring-up steps run serially even in `d`. [HAL DMA control and RX transfers](../platform/Drivers/STM32N6xx_HAL_Driver/Src/stm32n6xx_hal_i3c.c#L4514) · [IRQ dispatch](../platform/FSBL/Core/Src/stm32n6xx_it.c#L270) · [DMA event callback](../interface/platform/platform_utils.c#L690) · [Per-controller transport storage](../interface/vl53l9/vl53l9_platform.c#L44)

## Build and bench test

```sh
make -C platform/FSBL/ranging_multi_i3c_d1_dual_i3c -j4 all
python3 tests/dual_d1/run_tests.py
```

Open [dual-i3c-d1.code-workspace](../dual-i3c-d1.code-workspace) and select **D1 dual I3C RAM (ST-LINK)**. Use the board's existing development-boot settings. Load the [experimental ELF](../platform/FSBL/ranging_multi_i3c_d1_dual_i3c/vl53l9-nucleo-n657_D1_dual_i3c.elf) into RAM and continue from `main`. The launch uses secure Cortex-M55, SWD AP1 and connect-under-reset.

Start serial capture at 921600 8N1. Replace `/dev/ttyACM0` with the ST-LINK UART device if necessary.

```sh
stty -F /dev/ttyACM0 921600 cs8 -cstopb -parenb -ixon -ixoff -crtscts raw -echo
cat /dev/ttyACM0 | tee "d1-dual-i3c-$(date +%Y%m%d-%H%M%S).log"
```

After the `[D1 DUAL-I3C]` prompt, send one command per fresh RAM boot from another terminal.

| Command | Bench configuration | Expected result |
| --- | --- | --- |
| `printf 'a' > /dev/ttyACM0` | A alone on I3C1 | A on I3C1, 0x2A / instance 1, `[D1 PASS] mask=0x1` |
| `printf 'b' > /dev/ttyACM0` | B alone on I3C2 | B on I3C2, 0x2B / instance 2, `[D1 PASS] mask=0x2` |
| `printf 'd' > /dev/ttyACM0` | Both connected on separate buses | Both controller reports and `[D1 PASS] mask=0x3` |

For each selected bus require three initial expected NACKs while reset is held, a later default-address NACK after the volatile move, a bus-tagged ENTDAA record, `calibration_bytes=2332`, `dma_verified=1`, `fsm=2`, zero health/error readings and a READY controller with `error=0x0`. For a failure, keep the entire UART capture, including the bus-tagged `[D1 FAIL]`, `[D1 BUS FIRST]` where available and its PRE/POST samples. A failure stops both sensors. Independent I3C wiring leaves the PG2 clock, ground and supply shared, so a dual-mode failure can still involve those shared signals.

The experimental ELF and BIN build successfully. All 64 D1 host cases passed, and the build emitted two existing HAL DMA extension warnings. The 3,746-file protected baseline matched its SHA-256 manifest. Bench validation is pending.
