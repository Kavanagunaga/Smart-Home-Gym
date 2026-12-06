# Experimental dual VL53L9CX Ethernet depth viewer

[Source inspection](../../docs/DUAL_ETHERNET_VIEWER_INSPECTION.md) covers the verified acquisition loop, buffers, and E3 transport.

| Viewer | Sensor | Connector | I3C | SDA / SCL | XSHUT / INTR | External clock |
|---|---|---|---|---|---|---|
| Left | B, id=0 | CN6 | I3C2, 0x29 | PB11 / PB10 | PO5 / PB13 | PA0 / TIM2_CH1 |
| Right | A, id=1 | Arduino | I3C1, 0x29 | PC1 / PH9 | PD8 / PD9 | PG2 / TIM14_CH1 |

Carry over the verified wiring and power setup. PA0 and PG2 each supply 12.5 MHz to their respective sensor. Keep the clock outputs electrically separate.

## Build and host commands

Run from the project root. The Makefile uses the installed GNU Tools for STM32 14.3.1+st.2. Set `TOOLCHAIN_DIR` if the bundle was installed elsewhere.

```bash
make -C platform/FSBL/ranging_multi_i3c_cn6_arduino_eth_vis -j8
QT_QPA_PLATFORM=offscreen python3 -B -m unittest discover -s tests/ethernet_dual -v
python3 -m tools.ethernet_dual.viewer --live
python3 -m tools.ethernet_dual.viewer --playback captures/dual_60s
```

The viewer requires NumPy and PyQt5. On Ubuntu these are available as `python3-numpy` and `python3-pyqt5`. After launching the viewer, use **Start receiving**. Both panels use the selected distance scale. **Measured depth** uses nearest-neighbor drawing from the original samples. **Presentation** can interpolate the display with masking for invalid pixels. Hover either plot for its measured value and coordinate. **Record original ZF32** writes independent sensor indexes and NumPy files with the original float32 bit patterns. Playback uses the recorded arrival offsets and checks each shape, dtype and CRC. It also opens existing E3 recordings and E2 captures.

The acquisition display estimates the native frame counter rate from each sensor's board-side EXTI timestamps, with a two-second window and a one-second stale threshold. The displayed rate counts distinct complete frames painted by each panel. The receive rate counts complete CRC-verified frames over host elapsed time. UDP missing counts refer to transmission sequences and can decrease during reordering. The board's queue drops and native sensor gaps are reported separately. A stream with no recent complete frame retains its last image with a stale marker. Legacy E3 v2 data appears on the right for the existing Arduino-only E3 image.

## Protocol and ownership

VL9D v3 reuses the 64-byte E3 header, with the sensor ID in the big-endian uint16 at byte 10. IDs 0 and 1 each have an independent transmission sequence starting at one for each session. Native frame counter and EXTI timestamp remain separate fields. The board logs the same counter in its UART summary. The 64-bit timestamp is monotonic board time in microseconds at the millisecond resolution of the EXTI tick. Every complete frame contains exactly 9,072 little-endian IEEE binary32 bytes in mm, split into seven 1,200-byte payloads and a 672-byte tail. Fragment CRC covers the header including sensor ID and the payload, with its CRC field zeroed. Whole-frame CRC covers the original sample bytes.

VL9S v3 keeps the twenty E3 status counters in E3 order, adds a big-endian uint32 sensor ID at byte 92 and moves the status CRC to byte 96. Length is 100 bytes. Counts for captures, processing, gaps, queue drops and transmitted sequences are per sensor. Ethernet service and DMA health fields describe the shared MAC. START/keepalive and STOP are unchanged VL9C v2 messages. The board checks the peer IP, port, session and command CRC. STOP drains queued frames and emits one final report per sensor. The inactive control lease is five seconds. The receiver keys bounded assembly by session, protocol generation, sensor ID and transmit sequence. A corrupted sensor ID fails fragment validation. Expired or conflicting assemblies are retired.

The factory loop processes the previous sensor's completed raw buffer while the current sensor can own a distinct raw buffer through I3C DMA. The dual overlay copies the previous sensor's ZF32 into one of two CPU-owned slots for that sensor before the transform buffer is reused. The single ETH TX owner schedules complete frames round-robin across nonempty streams. Snapshot slots remain reserved through final fragment TX completion. The E3 adapter copies each pbuf into its dedicated Ethernet DMA slot. Foreground Ethernet service runs during the existing I3C wait, GPIO wait, trigger pacing, delay and transform checkpoints. The inherited adapter polls both RX channels and records the first abnormal interrupt. A terminal I3C or Ethernet error asserts both XSHUTs and leaves DMA storage reserved until reset. The experimental firmware requires both sensors. Single-stream, frozen and absent-sensor cases are exercised on the host.

At 25.6 fps per sensor the predicted stream is about 410 UDP datagrams/s and 3.93 Mb/s of application UDP payload including headers. The actual service gap, queue drops and sustained rates require bench measurement.

## Build and regression evidence

- [ELF](../../platform/FSBL/ranging_multi_i3c_cn6_arduino_eth_vis/vl53l9-nucleo-n657_dual_ETH_VIS.elf) SHA-256 `4d7b757982e49de85ac8ffb80a40e39be8f9f8921c4ff80ecaf96fcb0af3d089`
- [BIN](../../platform/FSBL/ranging_multi_i3c_cn6_arduino_eth_vis/vl53l9-nucleo-n657_dual_ETH_VIS.bin) SHA-256 `34da0617b7aacff59f491a98ce9b9806ae9661beed22a842d955b35627aa8002`
- [MAP](../../platform/FSBL/ranging_multi_i3c_cn6_arduino_eth_vis/vl53l9-nucleo-n657_dual_ETH_VIS.map). Secure RAM image and vector table start at `0x34180400`. The 36,480-byte CPU stream state is in ordinary .bss. The ToF heap reservation stays at `0x34200000..0x342C8000`. Ethernet descriptors occupy `0x34300000..0x34300180` and packet memory `0x34302000..0x34312480` with exclusive upper bounds. The E3 linker and MPU settings govern both Ethernet regions.
- Clean build succeeded. The pinned STM32N6 HAL emits two existing `-Wmaybe-uninitialized` warnings in `stm32n6xx_hal_dma_ex.c` at lines 2388 and 4525.
- New suite 15/15, including the generated C wire/ownership fixture with ASan/UBSan, real localhost START/STOP and an offscreen Qt paint check. E3 14/14, E2 20/20 plus its C wire checks, E1 receiver 5/5 plus E1 core/TX checks, E2 RX/console fixtures, E3 trigger 15/15, D1 64/64 and I3C async 27/27. The localhost checks used an execution context permitting loopback UDP.
- SHA-256 comparisons matched all 2,125 pre-existing files in the protected current-workspace snapshot, including the single-sensor, E1–E3 and original factory-based dual sources, images and launch configurations.

## Physical acceptance

1. Keep B connected to CN6 and A on the verified Arduino wiring. Use the existing development-boot setup and connect CN11 to the same Ubuntu Ethernet interface used for E3. Confirm Ubuntu has `192.168.77.1/24` and routing to board `192.168.77.2` on that interface. Close other E3 or dual-view listeners on UDP port 50000.

   ```bash
   iface=enp2s0   # Replace with the dedicated Ethernet interface.
   ip -4 addr show dev "$iface"
   ip -4 route get 192.168.77.2
   ss -lun 'sport = :50000'
   ```

2. Capture the ST-LINK UART at 921600 baud, 8N1. Change the device to the board's current enumerated port. If a serial terminal already has it open, use that terminal's logging instead of opening another reader.

   ```bash
   uart=/dev/ttyACM1
   stty -F "$uart" 921600 cs8 -cstopb -parenb -ixon -ixoff -crtscts raw -echo
   cat "$uart" | tee dual_eth_uart.log
   ```

3. Open [dual-ethernet-viewer.code-workspace](../../dual-ethernet-viewer.code-workspace) in VS Code. Select **Experimental dual Ethernet depth RAM (ST-LINK)**. Manually launch and continue at `main`. The launch entry retains secure Cortex-M55 SWD/AP1 and the verified FSBL RAM-load settings. Keep the CPU running once MAC RX is active. Look for these UART lines.

   ```text
   [DUAL CLOCK] timer_hz=200000000 B_PA0_hz=12500000 A_PG2_hz=12500000
   [DUAL DAA] id=1 bus=I3C1 addr=0x29 ...
   [DUAL DAA] id=0 bus=I3C2 addr=0x29 ...
   [DUAL READY] id=0 sensor=B bus=I3C2 ...
   [DUAL READY] id=1 sensor=A bus=I3C1 ...
   [E1 LINK] up speed=100Mbps duplex=full
   [DUAL FRAME] ... id=0 sensor=B bus=I3C2 ... frame=... center_mm=...
   [DUAL FRAME] ... id=1 sensor=A bus=I3C1 ... frame=... center_mm=...
   ```

4. Run a 60-second headless recording. The interval starts on the first complete frame. Use a fresh recording path. Optionally capture Ethernet traffic in another terminal with `sudo tcpdump -ni "$iface" -w dual_eth.pcap 'udp port 50000 or udp port 50001 or arp'`.

   ```bash
   set -o pipefail
   python3 -m tools.ethernet_dual.receiver --seconds 60 --record captures/dual_60s | tee dual_eth_udp.jsonl
   ```

   Check that both IDs advance over the same 60 seconds with acquisition rates near the previous 25.6 fps per sensor. Compare each stream's transmitted, received and missing counts, sensor gaps, queue drops, and recording drops. Require both final board statuses, valid frame CRCs and zero ETH `irq_errors`, `hal`, `dma`, and `mac` errors. Check the UART for either bus's first error and retain any first Ethernet abnormal interrupt. Compare per-sensor UART center distances against recorded array element `[21, 27]` for the **same sensor and native frame ID**. UART prints one decimal place. Use a nonoverlapping scene or move a target in front of only one sensor at a time to distinguish the two maps.

5. After the headless receiver exits, start the live viewer. Move a target first in front of B and then A while the other scene stays stationary. Confirm the left and right maps respond independently, their axes and depth hover match the hardware, and acquisition, reception and displayed rates appear separately. Record a short trial and play it back using its recording directory. Keep the UART and UDP JSON logs with the result.

To roll back, open `factory-dual-i3c.code-workspace` and manually RAM-load its original ELF. The experimental test uses no OTP or option-byte programming. Board acceptance is pending.
