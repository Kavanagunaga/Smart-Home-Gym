# E3 second-trigger timeout investigation

E3 completed the first capture, then waited 1,000 ms for a new PD9 falling interrupt on attempt 2. PD9 was high before the trigger and at timeout. The IRQ generation stayed at 1, EXTI pending was clear, and the sensor reported streaming with error status bit 4 set. The receiver logged zero datagrams. The leading diagnosis is that the trigger reached the sensor before the previous frame's end-of-frame activity had retired into interframe blanking. The supplied trace lacks the first trigger timestamp, the ACK timestamps and pre-trigger error status. Those omissions prevent assigning the bit transition or proving the cause from that run alone.

## Source trace

| Boundary | Known-working Stage 4 | E3 before this patch |
| --- | --- | --- |
| Trigger configuration | AR_PRECISION, then explicit manual sync in `app/ranging_i3c/vl53l9_app.c:256` | Generated from E2 with the same profile and manual override |
| GPIO arm and trigger | `app/ranging_i3c/vl53l9_app.c:309` begins diagnostics. `interface/platform/platform_utils.c:130` clears stale software and pending EXTI state, snapshots the generation and verifies PD9 high. Trigger follows arm. | Same ordering. The second arm returned zero and recorded generation 1 with PD9 high. |
| Interrupt wait | `interface/platform/platform_utils.c:561` requires a generation change, then the app clears the software flag. The falling callback at line 695 increments the generation. | Same generation check and 1,000 ms timeout. E3 runs Ethernet service while waiting. No current-frame generation was observed in the supplied trace. |
| Read and ACK | `app/ranging_i3c/vl53l9_app.c:334` prepares the isolated raw allocation before DMA. The code waits, clears the DMA event, completes cache/ownership handoff, then calls `vl53l9_get_frame_async_ack()` at line 392. | Same data and control ordering. In both builds, the driver verifies FRAME_READY before DMA and again during ACK. The ACK function reads DSS and status before command 0x06. See `drivers/vl53l9/vl53l9.c:735` and `drivers/vl53l9/vl53l9.c:785`. |
| Next loop | Parse frame metadata, print a frame-rate line through UART, swap buffers and arm the next capture. | E3 replaced the frame-rate print with counter/reporting and a bounded Ethernet service pass. It has no guaranteed minimum gap. |

The old E3 log's `last_captured=1` is assigned after the DMA wait, cache finish, ACK return and metadata parse. The first ACK therefore returned success in software. PD9 high before attempt 2 also supports release of INTR. The stock command helper at `drivers/vl53l9/vl53l9.c:934` returns when the COMMAND register clears. It does not verify that FRAME_READY went low, that the sensor reached interframe, or that a new exposure started. The GPIO software-flag clear after the interrupt is separate from the sensor ACK command.

### Ranked explanations

1. **Early trigger.** Frame 1 already reached INTR at 385 ms, and the second trigger call was about 11 ms later. That interval includes I3C readout and ACK, and does not measure trigger-to-trigger or ACK-to-trigger spacing. The flag and lack of a second edge fit a request outside the allowable phase. With pre-trigger error clear, a timeout that leaves FRAME_READY clear and the device counter unchanged while bit 4 rises supports this interpretation.
2. **Missed interrupt.** The new arm succeeded and the falling generation stayed at 1, with PD9 high at timeout. Those observations make a missed level-held assertion less likely. A timeout with FRAME_READY set or a new sensor frame counter points toward signaling or the host IRQ path. E3 still stops on the missed generation even if the diagnostic read finds ready.
3. **First frame incompletely retired or earlier error.** A successful ACK return and high pin do not establish sensor-side release of FRAME_READY. The new post-ACK samples verify both. A bit already set after ACK 1 or before trigger 2 places the error before that trigger. The new firmware reports and stops on such a flag instead of sending another command.

## Configured timing and ST references

- `CONF_USECASE` is AR_PRECISION by default in `app/vl53l9_app_conf.h:31`. Its entry in `app/vl53l9_utils/vl53l9_utils.c:44` selects short context, binning 2 (54×42), short DSS with default index 3, ultra-low power, 10 ms requested exposure and a 33,333 µs frame-period setting. The profile setter initially writes autonomous sync. The application explicitly sets manual sync before starting. Its new log verifies sync 1, period, short context and ultra-low power from register readback. The exposure getter reports rounded milliseconds. The installed shot calculation resolves the requested 10 ms to about 9.5665 ms of programmed static exposure by the driver's formula, before dithering and other firmware phases. See `drivers/vl53l9/vl53l9.c:539`.
- ST lists manual trigger as command 5 and I3C ACK as command 6, and identifies `FRAME_READY` at 0x008E, `COMMAND_ERROR` at 0x008D and the blanking error at `ERROR_STATUS` 0x0066 bit 4. Manual requests can be ignored during an active frame. The guide separates low-power entry from the interframe phase and estimates about 100 µs for low-power entry. The documented falling edge is the new-frame signal. [UM3683 Rev 5, Tables 8, 10, 12 and 16, sections 2.6.2–2.6.3 and 2.7](https://www.st.com/resource/en/user_manual/um3683-programming-guide-stmicroelectronics.pdf)
- I3C end-of-frame is gated by readout and the ACK command. ST's example readout for 54×42 at 10 Mbps is about 11.8 ms, which is an approximation and not a measurement of this project. A trigger arriving outside interframe blanking can be ignored. The periodic configuration discussion in AN6522 refers to autonomous mode. The read-back 33,333 µs setting is therefore used as a **host pacing policy** in manual mode. It is not a documented hardware minimum for all manual profiles. [AN6522 Rev 2, section 2.1](https://www.st.com/resource/en/application_note/an6522-guidelines-for-tuning-ranging-profiles-with-vl53l9cx-stmicroelectronics.pdf)
- The I3C data is held until the host acknowledges it. This is why the guard runs after the DMA and cache ownership finish, with ACK after the remaining DSS/status reads. [DS14879 Rev 9, section 5.3](https://www.st.com/resource/en/datasheet/vl53l9cx.pdf#page=24)

## E3-only correction

- `Src/e3_sensor.c` and `Inc/e3_sensor.h` implement readback, pacing, sensor retirement and a two-attempt RAM trace. Profile configuration failure is now checked. Starting with attempt 2, the next command requires a successful preceding ACK, released FRAME_READY and PD9, elapsed read-back frame period measured from prior trigger-command clear, and at least 1 ms after observed release. The 1 ms margin is a conservative host choice, not a part specification. The current policy caps nominal trigger cadence at about 30 Hz. The DWT delta is wrap-safe and the pace has a SysTick timeout for a stopped cycle counter. Deadline waiting calls the existing bounded Ethernet service.
- ACK return failures propagate directly. On a successful ACK, E3 checks FRAME_READY immediately and, if needed, on each new millisecond for up to 30 ms while servicing Ethernet. It requires FRAME_READY clear, PD9 high, no EXTI falling pending and clear COMMAND_ERROR. No second ACK is issued. ERROR_STATUS is checked before every new trigger and after verified ACK of the first two attempts. On a PD9 timeout, the firmware records sensor registers before fault handling. It neither retries the trigger nor accepts a ready register in place of an interrupt.
- `overlay.py` and the E3 Makefile generate private app, event and driver sources. The trigger and ACK command writes are bracketed by DWT stamps, with a third stamp when COMMAND is read as zero. The existing falling ISR captures its DWT stamp in RAM. Foreground samples record PD9 high/low and EXTI pending at ordered stages. INTR deassertion is bracketed between the last low sample and the first high sample. No rising-edge interrupt was added.
- The trace covers pre-trigger sensor status, command write/clear, the falling IRQ generation and timestamp, GPIO wait return, clean DMA retirement, ACK write/clear/return, release confirmation and parsed frame ID. The first two successful attempts are printed once and the latest two attempts are dumped on a sensor failure. `cyc` fields are unsigned DWT ticks and `core_hz` is in the configuration line. `ack_rc` records the original ACK API result, `release_rc` and `ack_cmd_error` distinguish follow-up checks. Missing landmarks mean the acquisition stopped before reaching them.
- E3 still processes the **previous** completed raw buffer while the current raw DMA is in flight. Its sensor frame ID and frame-ready timestamp stay associated with the previous buffer. The E3 network scheduler, two snapshots, wire format, host tools, Ethernet sections, clocks, and security configuration retain their existing implementation. Stage 4, E1 and E2 sources and outputs passed the baseline hash checks.

## Build and regression results

Run the focused ASan/UBSan regression with `python3 tests/ethernet_e3_trigger/run_tests.py` after building. It compiles the real generated trigger prelude and event wait against a time/IRQ model and checks the generated source's DMA/ACK and previous-frame timestamp ordering. The old prelude fails the early-trigger model. The current code passes 15 cases, including an IRQ during the trigger call, delayed and missed interrupts, a no-frame timeout, ACK bus and command errors, delayed or stuck release, a pre-existing blanking flag, cycle wrap, a stuck cycle counter and a network fault during pacing. The old-source negative control models a particular guard threshold. It reproduces the symptom under that hypothesis and does not prove the sensor's exact boundary. Existing I3C lifetime/cache (27) and E2 Ethernet RX (26) checks also passed.

The forced build completed with zero errors and the two pre-existing `stm32n6xx_hal_dma_ex.c` warnings at lines 2388 and 4525. GNU size is 182,928 text, 9,248 data and 1,110,636 reported BSS bytes. The change adds 640 BSS bytes relative to the backed-up E3. Ethernet descriptors remain 384 bytes at `0x34300000` and packet storage 66,688 bytes at `0x34302000`. The RAM vector stays at `0x34180400`.

- [Exact source and test patch](../../../.backups/ethernet_e3_trigger_baseline_20261119T072706Z/source_changes.patch)
- [Generated acquisition and IRQ diffs with the private driver compared against its stock source](../../../.backups/ethernet_e3_trigger_baseline_20261119T072706Z/generated_changes.patch)
- [Backup manifest](../../../.backups/ethernet_e3_trigger_baseline_20261119T072706Z/baseline_manifest.json) and [archive checksum](../../../.backups/ethernet_e3_trigger_baseline_20261119T072706Z/archive.sha256). The archive contains 1,426 pre-change files, including the failing E3 ELF and receiver log. Its SHA-256 is `254f51f2f4565c96f47d41d55078fdbfd1ddbf84520d132b7e16939911d2da96`.
- [Build verification and output hashes](../../../.backups/ethernet_e3_trigger_baseline_20261119T072706Z/build_verification.json)

## Manual 30-second RAM-load acceptance

1. Use the established single-sensor wiring, development boot and Ethernet setup. Open [ethernet-e3.code-workspace](../../../ethernet-e3.code-workspace), select **Ethernet E3: continuous depth RAM (ST-LINK)** and confirm the [rebuilt E3 ELF](../ranging_i3c_eth_e3/vl53l9-nucleo-n657_ETH_E3.elf). From the project root, use a fresh UART file and continue promptly from `main` after manual RAM-load.

   ```bash
   stty -F /dev/ttyACM0 921600 cs8 -cstopb -parenb -ixon -ixoff -crtscts raw -echo
   cat /dev/ttyACM0 | tee "e3_trigger_$(date +%Y%m%d-%H%M%S)_uart.txt"
   ```

2. On Ubuntu, close any previous headless or GUI receiver on UDP/50000. Run the existing receiver in a separate terminal. The 30 seconds start at the first complete frame.

   ```bash
   set -o pipefail
   stamp=$(date +%Y%m%d-%H%M%S)
   python3 -m tools.ethernet_e3.receiver --duration 30 \
     --output "captures/ethernet_e3/trigger_fix_${stamp}" | tee "e3_trigger_${stamp}_stats.jsonl"
   ```

3. In UART, require `[E3 SENSOR CONFIG] sync=1 period_us=33333`, two ordered trigger and ACK traces, increasing generations, confirmed releases, advancing parsed frame numbers and zero sensor error bytes. The gap from attempt 1 `trigger_cleared` to attempt 2 `trigger_write` should be at least 33,333 µs, with the 1 ms release margin also met. Keep the full log if the fault occurs. Use `timeout_status`, pre-trigger error, post-ACK error and PD9 generation to separate early trigger, signaling and failed retirement.
4. Confirm continuous 30-second output from the actual board. Use the final receiver JSON for processed/captured FPS, valid CRC-checked frame count, sequence/counter gaps, board sent count, `irq_errors` and HAL/DMA/MAC fields. The sensor path must continue without a sensor error, blanking fault or I3C DMA failure. Collect the UART and receiver JSON together. **This hardware acceptance is pending.**
