# Ethernet E2: one real processed depth frame

E2 captures one completed **54×42 ZF32** output, drains the second raw capture required by the existing pipeline, stops ranging, verifies standby, then initializes Ethernet and sends the snapshot. It never runs Ethernet or lwIP during acquisition. It does not implement continuous streaming, a live GUI or dual sensors.

No hardware was downloaded/run and no network settings were changed during implementation. A real board capture and UART comparison are the manual acceptance steps below. Host-test fixtures are synthetic, temporary and are not offered as measured depth images.

## Build and preserved configurations

From the project root:

```bash
make -C platform/FSBL/ranging_i3c_eth_e2 -j4 all
```

ELF: `platform/FSBL/ranging_i3c_eth_e2/vl53l9-nucleo-n657_ETH_E2.elf`, with matching BIN/MAP. This is an independent hand-maintained Make target using the existing STM32 GCC 14.3.1+st.2 toolchain; it does not invoke the original/E1 build. Override `TOOLCHAIN_DIR=/path/to/bin` if necessary, followed by a forced `make -B` when compiler/options change.

Original `ranging_i3c`, `ranging_i3c_eth_vis`, `.ioc`, `.cproject`, `.vscode/launch.json`, E1 Python receiver and their outputs are unchanged. E2 reuses E1's memory/identity sources, HAL configuration, linker and pinned dependencies without modifying them. Its RX adapter/IRQ board are now E2-private copies with the first-abnormal-interrupt diagnostic and strict containment described in `platform/FSBL/eth_e2/ETH_RX_DIAGNOSTIC_REPORT.md`. E2 code and its private main/acquisition/header overlays live under `platform/FSBL/eth_e2/`.

The initial real-image E2 transfer has passed hardware validation. The RX diagnostic build reproduced startup starvation before its first poll. The current E2-only correction immediately services RX after MAC startup, removes live-RX sleeps and blocking TX/MDIO/UART waits, and retains the first-error recorder and stop on **any** abnormal callback. See [ETH_RX_STARTUP_REPORT.md](../../platform/FSBL/eth_e2/ETH_RX_STARTUP_REPORT.md) for the exact source trace, diff location, tests, backup and manual retest. An incomplete transfer on a diagnostic stop is intentional containment; retain its evidence before E3.

Read-only checks and host tests:

```bash
python3 tools/ethernet_e2/verify_build.py
python3 tests/ethernet_e2_rx/run_tests.py
python3 tests/ethernet_e2_rx/run_console_tests.py
python3 tests/ethernet_e2/run_wire_tests.py
python3 -m unittest discover -s tests/ethernet_e2 -p 'test_*.py'
```

## Ubuntu prerequisites

Reuse the Ethernet NIC, cable, static addresses and firewall setup already validated in E1: Ubuntu `192.168.77.1/24`, STM32 `192.168.77.2/24`, host UDP/50000, board UDP/50001, no gateway. No new wiring, sensor jumper, clock or boot setting is required. The same UID-derived local MAC is used. Do not overwrite a working network profile. If the E1 setup has been removed, follow `tools/ethernet_e1/README.md` and its address-conflict checks manually.

Close the E1 UDP receiver and any other application bound to UDP/50000. A read-only check is:

```bash
ss -lunp | rg ':50000'
ip -4 route get 192.168.77.2
python3 -c 'import numpy, matplotlib; print(numpy.__version__, matplotlib.__version__)'
```

Array storage and plotting require NumPy and Matplotlib; UDP/control/CRC use the Python standard library. Host tests used Python 3.10, NumPy 1.21.5 and Matplotlib 3.5.1 from Ubuntu packages. If those packages are absent, install `python3-numpy` and `python3-matplotlib` using Ubuntu's package manager manually, then rerun the host tests. No Python package or environment was installed/changed automatically.

The active Ubuntu firewall must permit inbound board UDP/50000 and outbound host UDP/50001. E2's START control goes in the same direction as E1's validated host ACK; no new port is introduced. Optional manual capture:

```bash
IFACE=enp3s0  # replace with the actual E1 wired NIC
sudo tcpdump -ni "$IFACE" -vv -X 'arp or (udp and (port 50000 or port 50001))'
```

## 1. Record a fresh UART log

Use the existing working ST-LINK UART at 921600, 8N1. Record a **fresh file per E2 run**; sensor frame IDs can restart on reset. Stop other serial readers first. Use your terminal's logging feature, or manually choose the actual port from `/dev/serial/by-id/` and run:

```bash
UART=/dev/serial/by-id/REPLACE_WITH_THE_EXISTING_STLINK_PORT
stty -F "$UART" 921600 cs8 -cstopb -parenb -ixon -ixoff -crtscts raw -echo
cat "$UART" | tee e2_uart.txt
```

Leave this terminal running before starting firmware. `tee` truncates the old log intentionally. Do not combine logs from multiple boots. These are manual UART commands, not actions performed by the implementation tools.

## 2. Start the one-frame receiver

In a second terminal, from the project root:

```bash
python3 tools/ethernet_e2/receiver.py \
  --bind 192.168.77.1 --port 50000 \
  --board 192.168.77.2 --board-port 50001 \
  --output captures/ethernet_e2
```

It selects a fresh nonzero 32-bit session nonce and sends CRC-checked START controls every 0.5 s until the first valid fragment. The firmware captures before receiving START; START identifies the immutable snapshot's transfer session, not a command to recapture. The receiver waits up to 90 s overall and 2 s from the first fragment for all eight. These host/network bounds do not change the sensor's existing 1000 ms waits.

After complete packet/frame CRC validation it saves a new session/frame directory containing:

- `depth.npy`: original row-major `(42,54)` little-endian float32 values.
- `depth_zf32le.bin`: exactly **9072** original serialized bytes, including invalid representations.
- `metadata.json`: frame/session IDs, observed timestamp, frame CRC, units, validity convention and center/ROI statistics.

It returns a CRC-checked frame ACK after validating/saving the complete UDP frame. UART comparison initially remains pending. After this run's UART log includes SESSION and DONE, use the visualizer's `--uart-log` below to verify the same frame's center/ROI/counts, original center bits, CRC, timestamp and session before accepting the experiment. Existing output directories are not overwritten.

The current firmware queues UART while RX is active. Its text can reach the host log after the UDP frame. The receiver's optional inline `--uart-log` reads the file immediately and can report a missing session even though it is still arriving. Use the two-step command above and later visualizer comparison; receiver/protocol sources and frame bytes are unchanged. A host ACK alone does not replace the required UART MATCH.

## 3. Manually RAM-load E2

1. Keep the existing development RAM-boot configuration and the working single-sensor connections.
2. Open `ethernet-e2.code-workspace` in VS Code. Build using the command above or **Build Ethernet E2 only**.
3. Select **Ethernet E2: ONE depth frame RAM (ST-LINK)**. Inspect its program path to confirm the E2 ELF, not Stage 4/E1.
4. Manually start the configuration, then Continue if it stops at `main`.

Place the target at the intended distance before starting E2. The snapshot is captured before Ethernet comes up; moving the target afterward cannot change this image. For a 50 cm/100 cm comparison, perform two deliberate independent runs with separate UART logs/session directories.

The ST extension configuration preserves secure Cortex-M55, SWD/AP1, connect-under-reset and ELF RAM addresses. There is no prebuild/prelaunch task, external flash loader, option-byte operation or automatic conversion. Vector base remains `0x34180400`; the new entry address comes from the E2 ELF. No debugger or firmware download was launched automatically.

The first loop acquires raw frame A. The second loop acquires B while processing A, copies A's completed depth with A's ID/time, drains/acknowledges B and stops. B is not processed or transmitted; no third acquisition is triggered. Ranging stays stopped afterward; XSHUT is released during ranging initialization and remains released in standby. AP_CLK continues running.

## 4. Check results from this run

These are **format templates**, not claimed measurements:

```text
[E2] ONE real 54x42 ZF32 frame; Ethernet starts only after checked sensor stop
[E1 MEM] ... dcache=1
[TOF] DAA rc = 0
[TOF] vl53l9_init returned: 0
[TOF] Calibration returned: 0
[E2 STOP] vl53l9_stop rc=0 drained_frame=<B>
[E2 STOP] status_rc=0 fsm=2 command=0
[DEPTH] frame=<A> center=(27,21) center_mm=<value-or-NA> center_valid=<0-or-1> roi_mean_mm=<value-or-NA> valid=<n>/9
[E2 SNAPSHOT] frame=<A> timestamp_us=0x<16hex> bytes=9072 crc32=<8hex> center_raw_bits=<8hex>
[E1 RIF] ETH1 master_cid_mask=0x2 master_attr=0x3 slave_attr=0x3
[E1 MAC] HAL_ETH_Init rc=0 ... GPIO_security_ok=1
[E1 PHY] address=<discovered> id=0x0007C13<revision>
[E1 LINK] up speed=<negotiated>Mbps duplex=<negotiated>
[E2 SESSION] host-selected=<nonce>
[E2 TX] frame=<A> fragment=0/8 offset=0 payload=1200 rc=0
...
[E2 TX] frame=<A> fragment=7/8 offset=8400 payload=672 rc=0
[E2 DONE] session=<nonce> frame=<A> crc32=<crc> host_ack=1 fragments=8 bytes=9072 sensor_stopped=1
[E1 DMA] ... irq_err=0 rx_pool_empty=0 hal=0x00000000 dma=0x00000000 mac=0x00000000
[E2 SERVICE] poll_calls=<n> first_poll_delay_ms=<n> max_poll_gap_ms=<n> tx_backpressure=<n>
[E2 PRESERVED] I3C1_state=<state> error=0x00000000 dcache=1 TIM14_PSC=0 ARR=15 CCR1=8
```

`[E1 ...]` prefixes are retained from the network components; they do not mean E1 test messages are being sent. E2 now uses private nonblocking adapter/console scheduling. `[E2 TX] rc=0` means accepted; checked DMA completion and host CRC ACK are required for DONE. UART may print SESSION before link-up text because startup drains RX first. Sensor state FSM=2 is standby; Ethernet initialization must follow the successful E2 STOP status line.

Expected host templates:

```text
UART MATCH frame=<A> center/ROI/valid counts/CRC/timestamp/session
E2 COMPLETE session=<nonce> frame=<A> timestamp_us=<decimal> shape=42x54 bytes=9072 crc32=<crc> fragments=8 duplicates=<n> rejected=<n>
[HOST DEPTH] frame=<A> center=(27,21) center_mm=<same> center_valid=<same> roi_mean_mm=<same> valid=<same>/9
SAVED captures/ethernet_e2/session_<nonce>_frame_<A-padded>
```

Require all identity/CRC fields and depth text to agree. The timestamp is the MCU's frame-ready **wait-return observation** associated with A's raw buffer, extended to uint64 microseconds with **1 ms resolution**. It is not the send time, an exact exposure timestamp or a clock synchronized to Ubuntu.

## 5. Display the measured static frame

Replace `CAPTURE_DIR` with the exact directory printed after `SAVED`:

```bash
CAPTURE_DIR=captures/ethernet_e2/session_REPLACE_frame_REPLACE
python3 tools/ethernet_e2/visualize.py "$CAPTURE_DIR" \
  --uart-log e2_uart.txt --save "$CAPTURE_DIR/depth_heatmap.png"
```

This opens one static Matplotlib figure, not a live receiver/GUI. Move the pointer to inspect pixel coordinates/value in the status bar, or click a cell for a persistent annotation. Use `--no-show` for headless export only. Saved PNGs do not retain the interactive cursor, while the original NumPy/binary files retain every sample.

Cursor/click inspection requires a local graphical Matplotlib backend. On Ubuntu, install `python3-tk` manually if a GUI backend is missing, and run from a graphical session; `MPLBACKEND=TkAgg` can select it explicitly. A headless/SSH-only session can still validate the capture and export with `--no-show`.

The heatmap has 54 columns and 42 rows, row zero at the top, with one native cell per sample and `interpolation='nearest'`. No filtering, smoothing, spatial upsampling or invented values are applied to the stored frame. Colorbar units are millimetres. Gray cells are invalid according to the same finite `0 < depth_mm < 12000` predicate as UART; invalid originals are retained. Center is zero-based `(27,21)`; the 3×3 ROI is x=26..28, y=20..22. The title includes center/ROI values and valid count. The tool validates saved raw bytes/NumPy/CRC/metadata before plotting.

## Failure handling and rollback

| Symptom | Check |
| --- | --- |
| Sensor/PD9/DMA error before STOP | Retain the original stream diagnostics. Ethernet has not started; do not add retries or change clocks/timeouts. |
| STOP fails or FSM is not 2/command is not 0 | E2 intentionally refuses to start Ethernet. Preserve status and investigate the stop transition. |
| Waiting for START | Correct E2 receiver/ELF, same host addresses, outbound UDP/50001, receiver process still running and PHY/link. |
| Repeated old ASCII E1 traffic | Wrong ELF/configuration. Close E1 receiver and manually load E2 after reset. |
| Header/CRC rejection or missing fragment | No partial image is saved. Inspect tcpdump, errors, offsets and missing indices. |
| UART mismatch | Use this boot's complete fresh log. Compare frame/session/CRC/time before investigating numeric data. |
| Receiver saved a frame but board reports ACK timeout | Check reverse UDP/50001 and UART-log comparison failure; a saved CRC-valid image does not prove ACK delivery. |
| MAC/DMA error or established-link loss | E1 fail-stop/quarantine behavior is preserved; save diagnostics and reset manually. |

Frame fragments are transmitted **once**, without automatic retransmission or another capture. An incomplete/corrupt experiment requires a deliberate new E2 run, fresh receiver session/log and manual reset. The CPU snapshot and uncertain DMA storage remain retained. Network START/ARP deadlines are 60 s/5 s and ACK deadline is 10 s after transmission. No ranging timeout or profile is changed.

Stop the receiver/plot/serial logger when finished. Return to the original workspace/launch and untouched Stage 4 ELF to resume 33 fps ranging, or to E1's separate workspace/ELF for Ethernet-only tests. No source restoration is required. The verified full pre-E2 backup, including both configurations and outputs, is `.backups/ethernet_e2_baseline_20261118T060946Z_y07s1e9s/stage4_and_e1_complete.tar.gz`; extract elsewhere and verify its manifest before any deliberate disaster recovery.
