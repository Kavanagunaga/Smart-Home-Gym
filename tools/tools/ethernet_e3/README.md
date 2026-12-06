# Ethernet E3 continuous depth

Use the [second-trigger correction and 30-second retest procedure](../../platform/FSBL/eth_e3/TRIGGER_TIMEOUT_REPORT.md) for the current E3 build. The paced manual trigger has a nominal ceiling of about 30 Hz. Concurrent hardware acceptance remains pending.

E3 runs one VL53L9CX in the existing manual-trigger 54×42 ZF32 profile while ETH1 transmits depth to Ubuntu. The [E3 firmware](../../platform/FSBL/eth_e3/) and [RAM-load workspace](../../ethernet-e3.code-workspace) are separate targets. E2's verified one-frame run had zero Ethernet errors and a 1 ms maximum recorded poll gap. E3 requires its own concurrent I3C/ETH DMA board test.

## Scheduling and memory ownership

```mermaid
flowchart LR
    Sensor[VL53L9CX] -->|I3C1 GPDMA| Raw[Two cache-aligned raw buffers]
    Raw -->|Completed prior capture| Depth[54×42 ZF32 transform]
    Depth -->|CPU copies 9,072 bytes| Slots[Two CPU snapshot slots]
    Slots -->|One fragment per service pass| Bounce[ETH noncacheable TX slot]
    Bounce -->|ETH DMA, UDP| Host[Bounded Ubuntu reassembly]
    Host --> Record[Bounded NPY recording queue]
    Host --> Latest[Latest frame for both Qt views]
```

- E3 compiles [private generated overlays](../../platform/FSBL/eth_e3/overlay.py) from the baseline sources. The main overlay changes the entry call. The acquisition overlay keeps the original power reset, DAA, calibration, manual trigger, PD9 generation check, raw cache prepare/finish, async ACK and metadata parse. It offers the completed transform output with the **previous raw buffer's** sensor counter and frame-ready wait-return timestamp.
- PHY discovery, static addressing and lwIP initialization run before sensor streaming. The E2 link startup path enables MAC/RX during E3 service. Ethernet service runs within PD9 and I3C DMA waits, before each of the 13 top-level transform passes and after capture retirement. Individual passes, first-frame calibration work, synchronous I3C functions and diagnostic formatting can still create service gaps. Measure those gaps during the first board run.
- I3C DMA owns its selected raw buffer until the existing finish/ACK path retires it. Its aligned persistent control storage is 448 bytes. The two snapshot slots occupy 18,208 bytes of CPU `.bss` aligned to 32 bytes. A snapshot stays immutable until all eight fragment completions. If both slots are occupied, the new frame is dropped and counted. Lease expiry retires queued frames after the in-flight Ethernet TX is released.
- The E2 nonblocking adapter copies each pbuf into the existing 1,536-byte TX bounce buffer. It retains DMA ownership through descriptor completion and HAL release, with a 20 ms deadline and fail-stop on uncertainty. lwIP has one foreground owner. ETH1 IRQ priority is 7 and the existing PD9/GPDMA priority is 0. The pre-HAL recorder and error latch remain active. An Ethernet error ends network servicing and requests sensor standby at the next retired capture boundary. A sensor failure uses the existing status path.
- Ethernet Device descriptors occupy 384 bytes at `0x34300000` and Normal noncacheable packet storage occupies 66,688 bytes at `0x34302000`. The E2 MPU/RIF policy, D-cache and 800 KiB ToF heap / 192 KiB stack are reused. The linker keeps the sensor heap below the Ethernet island. Concurrent bus contention and RX burst tolerance require board measurements.

## Version 2 wire protocol

Board `192.168.77.2:50001`, host `192.168.77.1:50000`. The host sends a CRC-protected 24-byte `VL9C` v2 START (kind 1) every second. One nonce owns a five-second lease. STOP (kind 3) closes admission, drains the queue and requests final status.

`VL9D` v2 uses a 64-byte header and 9,072 original payload bytes. Header offset 56 carries a one-based transport sequence. Offset 60 is reserved/zero. Offsets 16 and 20 carry the original sensor frame ID and microsecond board timestamp. Dimensions are 54×42, units mm, samples little-endian binary32. Header integers are network order. Seven fragments carry 1,200 sample bytes and the last carries 672. CRC-32 covers the complete frame and each fragment header/payload with the fragment CRC field zeroed.

A CRC-checked 96-byte `VL9S` v2 status arrives approximately once per second. Kind 2 is final status on STOP. See [field names and order](protocol.py) and [counter sources](../../platform/FSBL/eth_e3/Src/eth_e3.c).

| Report field | Interpretation |
| --- | --- |
| `sensor_missing` / `board_window.sensor_gaps` | Gaps in captured sensor counters. The window value is the delta across the measurement. |
| `queue_dropped` | Processed frames skipped because both CPU slots were occupied. Frames processed without a subscribed host are outside the count. |
| `submitted`, `sent`, `abandoned` | Frames entering transport, frames completing all eight DMA releases and snapshots retired at session expiry. |
| Host `missing` | Highest observed transport sequence or board sent count minus unique completions. Provisional as packets reorder. Received final status establishes the transmitted denominator. |
| Host rejects, CRC rejects, expired, duplicates, late, out-of-order | Receive and assembly events. Up to eight partial frames are held for 250 ms with a recent 64-sequence history. |
| `relative_delay_ms` | Arrival delay relative to the minimum observed host/sensor clock offset. Absolute one-way latency requires a shared clock. |
| `udp_mbps`, `board_window`, `service_max_us`, `gap_max_us`, `transform_max_us` | UDP throughput, capture/processing FPS and DWT timing. Service CPU share estimates foreground service time with any preempting interrupts included. Service time is reported modulo 2³² microseconds. |
| `queue_high_water`, `irq_errors`, `hal`, `dma`, `mac`, `rx_pool_empty`, `tx_backpressure` | Queue occupancy, Ethernet health and single-slot TX backpressure. Collect the UART first-error record on failure. |
| `recording_dropped`, `recording_high_water` | Host disk-writer backpressure, separate from network loss. |

A frame carries 9,584 UDP payload bytes including E3 headers. At 33 fps the calculated load is about 2.53 Mb/s UDP payload and 2.67 Mb/s on untagged IPv4 Ethernet with framing and gaps.

## Build, checks and backup

From the project root.

```bash
make -C platform/FSBL/ranging_i3c_eth_e3 -j4 all
PYTHONDONTWRITEBYTECODE=1 python3 -m tools.ethernet_e3.verify_build \
  .backups/ethernet_e3_baseline_20261119T055114Z/baseline_manifest.json
QT_QPA_PLATFORM=offscreen python3 -m unittest discover -s tests/ethernet_e3 -v
```

The [E3 ELF](../../platform/FSBL/ranging_i3c_eth_e3/vl53l9-nucleo-n657_ETH_E3.elf) uses vector `0x34180400` and entry `0x341A4BB5`. The build had zero errors and two existing GCC maybe-uninitialized warnings in `stm32n6xx_hal_dma_ex.c:2388,4525`. Size is 182,928 text, 9,248 data and 1,110,636 reported BSS bytes including the reserved heap/stack and Ethernet sections.

Fourteen E3 checks passed, including the separately executed localhost UDP test. A sandboxed discovery run skips that one test when socket creation is denied. Tests cover C CRC/queue ownership, C/Python agreement, host reassembly, STOP/final status, corruption, loss/order, bounded recording, raw bit preservation, Qt offscreen rendering and release of replaced frames/images. The 30-second virtual replay used saved E2 samples and completed 981 of 990 simulated transmissions. The 60-second virtual replay used a synthetic moving patch and completed 1,961 of 1,980. Both deliberately omit one fragment every 100 frames. These are host checks with virtual arrival times. E2 RX (26), E2 wire (3), and I3C lifetime/cache (27) checks also passed.

The [pre-E3 manifest](../../.backups/ethernet_e3_baseline_20261119T055114Z/baseline_manifest.json) and [archive checksum](../../.backups/ethernet_e3_baseline_20261119T055114Z/archive.sha256) cover 1,153 original files, including build artifacts, workspaces, UART logs and captures. The post-build verifier matched all 1,153 files and modes. To return to E2, select its existing workspace, ELF and receiver.

## Manual E3A hardware gate

Reuse the validated single sensor wiring, direct Ethernet connection and development boot. Check `ip -4 addr show dev enp2s0` and `ip -4 route get 192.168.77.2`. Close the E2 receiver and any other UDP/50000 listener. Capture the UART at 921600 baud, 8N1. Use distinct log names per run.

```bash
stty -F /dev/ttyACM0 921600 cs8 -cstopb -parenb -ixon -ixoff -crtscts raw -echo
cat /dev/ttyACM0 | tee e3_30s_uart.txt
```

Open `ethernet-e3.code-workspace` and select **Ethernet E3: continuous depth RAM (ST-LINK)**. Confirm the E3 ELF and secure Cortex-M55, SWD/AP1 configuration. Manually launch and Continue at `main`. Avoid halting the CPU once MAC RX is active. Confirm sensor initialization, PHY ID, link-up and E3 banner. From a second terminal, run the 30-second low-motion trial, then the 60-second moving-object/person trial. The duration starts on the first complete frame.

```bash
set -o pipefail
python3 -m tools.ethernet_e3.receiver --duration 30 --output captures/ethernet_e3/low_motion_30s | tee e3_30s_stats.jsonl
python3 -m tools.ethernet_e3.receiver --duration 60 --output captures/ethernet_e3/moving_60s | tee e3_60s_stats.jsonl
```

The addresses above are defaults. Each output directory must be new. The NPY files retain original ZF32 bit patterns. `frames.jsonl` records the sequence, frame ID, board timestamp, host receive timestamp and CRC.

Collect both final JSON reports and UART logs. Verify advancing frames, measured FPS near the Stage 4 baseline, responsive depth, bounded occupancy and attributable losses. Record board/host bandwidth, max service gap, transform time, estimated service CPU share and disk drops. Require zero abnormal Ethernet/HAL/DMA/MAC errors and zero I3C errors. If the stream stops, retain the first abnormal record and E3 HEALTH/sensor diagnostics before resetting. Compare gap timing and ring current/tail/OWN evidence before adjusting rings or timing.

**Both board trials are pending.** Concurrent FPS, DMA health, service timing and loss remain hardware acceptance checks.

## E3B viewer

The viewer uses PyQt5 and NumPy with a Qt raster surface and native 54×42 image copies. The UDP worker publishes one immutable latest frame and the GUI updates both images from that reference. Recording has a separate eight-frame disk queue. For a fresh Ubuntu system the package names are `python3-numpy` and `python3-pyqt5`.

```bash
python3 -m tools.ethernet_e3.viewer --playback captures/ethernet_e2/session_e5045f04_frame_0000000001
python3 -m tools.ethernet_e3.viewer --synthetic
```

After E3A hardware validation, close the headless receiver and select Start receiving in the live viewer.

```bash
python3 -m tools.ethernet_e3.viewer --live
```

The measured view uses nearest-neighbor painting, shows pixel coordinates and original distance on hover, and reports center (27,21), the valid 3×3 mean and whole-frame valid fraction. The presentation palette maps the selected distance range through red, orange, yellow and green. The shared range stays fixed until the sliders move. Interpolation applies only to presentation. Invalid pixels stay visible in the measured view and black in presentation. **Record original ZF32** saves NPY and JSONL. **Save PNG** exports the current view.
