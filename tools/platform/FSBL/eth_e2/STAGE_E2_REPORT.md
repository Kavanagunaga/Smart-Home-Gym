# Ethernet E2 implementation and validation — 2026-11-18

E2 is implemented and build/host validation passed. **No real sensor image was captured by the development tools**: the first physical E2 transfer, heatmap and same-frame UART comparison remain the user's manual hardware acceptance. E1's successful PHY/link/ACK/DMA hardware results are the user's reported baseline, not a new E2 hardware measurement.

## One-shot architecture

The E2 target installs E1's proven Ethernet memory map before cache enable, then runs the original single-sensor initialization, DAA, calibration and processing configuration. It acquires raw A, acquires raw B while synchronously processing A, and copies exactly 9072 completed depth bytes with A's actual sensor ID counter and A's frame-ready observation time. The original 1000 ms DMA wait, ownership finish/cache invalidation, sensor ACK and metadata parse drain B before checked `vl53l9_stop()` and `vl53l9_get_status()` must report FSM=2/command=0. No third acquisition, second processed snapshot or depth retransmission occurs.

Only then does E2 initialize ETH1/LAN8742/lwIP and service network traffic. This separation includes ARP/ICMP responses, which can also invoke the existing blocking adapter. It prevents the E1 20 ms TX wait, MDIO or lwIP foreground service from entering the 33 fps sensor path. The resulting experiment establishes one stopped-acquisition transfer, not continuous/simultaneous ranging and Ethernet performance.

The snapshot is immutable CPU-owned memory. Packet serialization reads it into a CPU packet buffer; pbuf handling and the unchanged E1 adapter then copy into persistent Normal-NC DMA bounce storage. No DMA reads the cacheable snapshot directly. Existing E1 completion/error quarantine behavior remains intact, including manual-reset handling for uncertain TX or established-link loss. ToF allocations are retained for the lifetime of this single experiment; no pipeline is invoked again after its stack-local initialization data goes out of scope.

## Preserved baseline and backup

All **845** pre-E2 project files and their permissions remain unchanged, including Stage 4 and E1 source/configuration, ELF/BIN/MAP, `.ioc`, original debug files and the E1 Python receiver. The original ten clock/peripheral/security init functions are identical in the private E2 main. The private E2 acquisition overlay contains every original sensor statement in its original order, with additions and an entry-function rename only. No Stage 1–4 driver, platform, ISR, DMA or cache source was edited.

Verified complete backup:

`.backups/ethernet_e2_baseline_20261118T060946Z_y07s1e9s/stage4_and_e1_complete.tar.gz`

Archive SHA-256: `7238b35e4fb25a6327ff9300fbfa6302dfa41678302d1785e2cf3bf6d69470ad`.

All 845 archived members were individually checked against `baseline_manifest.json`. The sorted gzip/tar archive normalizes timestamps/ownership and preserves modes. Historical backups, Git/agent state and Python caches were excluded. Build logs, tests, exact overlay/source diffs, artifact hashes and final verification are stored beside the archive.

Unchanged Stage 4 ELF SHA-256: `829d8e562f2a316e1d1ef2f0d1fe19e466e8d195cba905db70ef9ff67e0ef556`.

Unchanged E1 ELF SHA-256: `357bd9de4014d3cb952ddd00525b1f0190b22c6573855dc6d30cdf6001acb497`.

## Added sources and source evidence

| Added path | Responsibility / evidence |
| --- | --- |
| `platform/FSBL/eth_e2/Core/Src/main.c` | E2 entry with the same pre-cache MPU setup and original TIM14/I3C/GPIO/system initialization. |
| `platform/FSBL/eth_e2/Src/vl53l9_app_e2.c:342` | Timestamp the successful synchronized frame-ready wait using the current raw-buffer index. |
| `platform/FSBL/eth_e2/Src/vl53l9_app_e2.c:373` | Synchronous postprocessing, actual previous sensor frame ID and snapshot before output reuse. |
| `platform/FSBL/eth_e2/Src/vl53l9_app_e2.c:391` | Preserve complete in-flight DMA drain, cache finish, sensor ACK and metadata parse. |
| `platform/FSBL/eth_e2/Src/vl53l9_app_e2.c:429` | Checked sensor stop/standby, same-frame UART statistics/CRC/time/raw-center bits, then return. |
| `platform/FSBL/eth_e2/Src/depth_protocol.c` | Bit-preserving snapshot, tick extension, explicit integer/float serialization, software CRC and control validation. |
| `platform/FSBL/eth_e2/Src/eth_e2.c` | Network starts only after stopped-sensor/snapshot guards; host-selected session, eight sends, complete-frame ACK and preserved-settings readback. |
| `platform/FSBL/eth_e2/Inc/` | E2 APIs and explicit E2-only compatibility header for unchanged E1 components. |
| `platform/FSBL/ranging_i3c_eth_e2/Makefile` | Independent object/output tree, original light processing and Arduino build selection. |
| `ethernet-e2.code-workspace` | Separate manual ST-LINK RAM launch and E2 build task. |
| `tools/ethernet_e2/` | Validating receiver, bit-preserving recording/statistics, static native heatmap, source/ELF verification and manual/protocol documentation. |
| `tests/ethernet_e2/` | C/Python cross-wire, ownership, malformed/missing/duplicate data, identity, statistics and visualization tests. |

Installed library evidence:

- `vl53l9_transform.c:512–525` synchronously copies the processed float depth output to the requested depth stream. `vl53l9_streams.h:31` defines its ZF32 format; E2 keeps the existing precision profile and `VL53L9_TRANSFORM_LIGHT=1`.
- The millimetre distance pipeline feeds the sharpener's explicitly named `_mm` thresholds (`vl53l9_transform.c:1099–1100`, `sharpener.h:69–78`) and passes the depth output without a metres conversion. `vl53l9_transform.c:1184–1185` sets invalid replacement to 12000.0; `vl53l9_controls.c:208–212` defaults replacement on. E2 does not alter these controls.
- `app/ranging_i3c/vl53l9_app.c:47–88` supplies the preserved validity predicate, center/ROI and tenths formatting. E2 prints that same function from its immutable snapshot. Python uses the same float32 accumulation and target VFMA tenths rounding; disassembly confirmed the target's fused multiply/add.
- `app/vl53l9_utils/vl53l9_utils.h:35` supplies the actual uint32 metadata frame counter. Metadata has no exposure timestamp; E2 explicitly labels its per-buffer wait-return observation with 1 ms resolution, not exposure/send time or Ubuntu wall time.
- `drivers/vl53l9/vl53l9.c:623` stop checks STREAMING and submits STOP, but command completion alone does not verify standby. E2 adds checked status after draining the DMA transfer rather than adding retries/delays.

Full integration research is `.backups/ethernet_feasibility_review/E2_MEMORY_PIPELINE_AUDIT.md`, citing the original and concrete E2 source.

## Networking and memory isolation

No networking dependency was upgraded/imported for E2: it reuses E1's matching HAL 1.4.0 ETH files, LAN8742 and lwIP sources/licenses at the revisions in `platform/FSBL/eth_vis/DEPENDENCIES.json`. The common E1 files are linked directly, byte-unchanged.

ETH GPIOs remain PF4/7/10/11/12/13/14/15 and PG11 AF11; these do not overlap PC1/PH9, PG2, PD8 or PD9. Ethernet uses its own internal DMA, not I3C GPDMA3/4/5. ETH IRQ remains priority7, versus I3C/GPDMA/PD9 priority0, and is enabled only after the sensor has stopped. ETH's HCLK/RMII selection changes no PLL, bus/timer prescaler or I3C timing. TIM14/PG2 still has PSC=0, ARR=15, CCR1=8.

E1's unchanged MPU map covers only descriptors (Device nGnRnE) and Ethernet data (Normal noncacheable), with privileged background access preserving the original ToF heap/BSS cache attributes and D-cache enabled. ETH-only RIF security setup occurs after sensor stop; it does not rewrite GPDMA security or memory-firewall partitions. No linker script was modified; E2 reuses E1's explicit reservations/assertions while preserving the original Stage 4 linker.

Final linked storage:

| Ownership | Address / size |
| --- | --- |
| CPU snapshot | `0x341AE260`, 9120 bytes including metadata/alignment; exactly 9072 sample bytes on wire |
| Persistent Stage 2/3 I3C storage | `0x341AD540`, 448 bytes |
| Newlib ToF heap | `0x34200000..0x342C7FFF`, retained 800 KiB |
| Stack reservation | retained 192 KiB |
| Device descriptors | `0x34300000..0x3430017F`, 384 actual bytes, 8 KiB reserved |
| Normal-NC ETH data/pools/heap | `0x34302000..0x3431247F`, 66688 actual bytes, 120 KiB reserved |

The snapshot and I3C storage are 32-byte aligned and disjoint from the Ethernet island and raw-buffer heap. Total Ethernet reservation remains 128 KiB. Source guards retain full padded ownership of I3C raw allocations; snapshot/serialization include no depth padding. The combined code/data/BSS fits the original 511 KiB code/data RAM region.

## Wire protocol and host behavior

`tools/ethernet_e2/PROTOCOL.md` records the exact offsets. The 64-byte VL9D v1 header has network-order integers, ZF32_LE samples, actual frame/session/time/dimensions/index/count/offsets and both CRCs. First seven payloads are 1200 bytes, eighth 672. CRC-32/ISO-HDLC matches `zlib.crc32`; no CRC peripheral/clock is introduced. No native packed struct, invalid replacement or allocation padding is transmitted.

The proposal left START unspecified; E2 defines a separately documented 24-byte CRC-protected VL9C START/complete-frame-ACK control. The host supplies a fresh nonce so repeated sensor IDs across resets cannot mix. Firmware latches one session and sends the snapshot once. Receiver validation/reassembly is bounded to one identity, accepts exact duplicates/out-of-order packets, rejects conflicts/malformed/corrupt input and reports missing indices rather than saving a partial image. It saves raw bytes, little-endian float32 `.npy` and JSON metadata before ACK.

The static viewer verifies the recorded raw/NumPy/CRC/metadata, masks invalid values separately, shows a native 54×42 grid with nearest display and millimetre colorbar, and supports cursor/click inspection. Center `(27,21)` and ROI x26..28/y20..22 use valid samples only. UART validation checks the same frame ID, values/counts, raw-center bits, CRC, timestamp and session. No artificial/smoothed depth image is supplied.

## Build and tests

Full forced build `make -C platform/FSBL/ranging_i3c_eth_e2 -B -j4 all` passed with **zero errors**, using GNU Tools for STM32 14.3.1+st.2. Two existing unchanged HAL warnings remain at `stm32n6xx_hal_dma_ex.c:2388` (`dest_q_node_info.nextnode_addr`) and `:4525` (`context_node`), both `-Wmaybe-uninitialized`. No new warning suppression was added.

GNU size: text **175088**, data **9244**, BSS **1096448** bytes. BSS includes retained stack/heap and Ethernet NOLOAD reservations. Vector remains **0x34180400**, E2 ELF entry is **0x341A31D9**.

ELF: `platform/FSBL/ranging_i3c_eth_e2/vl53l9-nucleo-n657_ETH_E2.elf`

ELF SHA-256: `c4c6b836ca5b4d63fc54ea2b4a42f70065034bbb84343d1e31c20522433fcd7a`.

| Verification | Result |
| --- | --- |
| Python protocol/reassembly/data/receiver/UART/static plotting | 20/20 PASS |
| Actual C serializer/snapshot/CRC/tick/control assertions under ASan/UBSan | PASS |
| All eight C packets versus independent Python struct/zlib bytes | PASS |
| Shuffled C packets reconstruct original 9072 float bit-pattern bytes | PASS |
| Existing I3C lifetime/cache suite | 27/27 PASS |
| Existing E1 TX ownership cases | 8/8 PASS |
| Existing MAC/lwIP wire/checksum cases | 2/2 PASS |
| Baseline845 files/modes, source invariants, ELF/MAP placement and RAM debug configuration | PASS |

No host test sends packets to the board or changes a NIC. The receiver's service loop uses an in-memory socket boundary during tests. Temporary synthetic plot fixtures are deleted. ASan/UBSan are fatal; only LeakSanitizer retains the established sandbox/ptrace exclusion. No hardware acceptance is claimed by host tests.

## Manual run and rollback

Follow `tools/ethernet_e2/README.md` for exact UART capture, Ubuntu receiver, E2 workspace/RAM-load, expected output, static visualization and failure diagnosis. Reuse validated E1 network settings. Start fresh UART logging and the E2 receiver before manually loading/running E2. Require successful DAA/init/calibration, stop FSM2/command0 before MAC init, eight correct fragments, full CRC, `UART MATCH`, and `E2 DONE host_ack=1`; verify zero new HAL/DMA/MAC errors and retained cache/TIM14 settings.

Typical commands after UART logging is configured:

```bash
python3 tools/ethernet_e2/receiver.py --output captures/ethernet_e2 --uart-log e2_uart.txt
# Manually run the E2 RAM configuration in ethernet-e2.code-workspace.
python3 tools/ethernet_e2/visualize.py CAPTURE_DIR --uart-log e2_uart.txt --save depth_heatmap.png
```

`CAPTURE_DIR` is the actual session/frame directory printed by the receiver. Firmware sends no fragment retries and captures no second processed image. Missing/corrupt data or ACK failure requires investigation and a deliberate new manual reset/session. Source-confirmed safety gates and host checks pass; actual sensor stop/link/data/heatmap comparison remain manual.

Rollback uses the untouched original Stage 4 ELF/configuration, or E1's workspace/ELF/receiver, with no source restoration. Restore from the full archive only for deliberate recovery, after extraction elsewhere and manifest verification.

No flash/debug launch/board execution, Ubuntu network change, OTP/option-byte write, `.ioc` regeneration, continuous streaming, live GUI or dual-sensor support was performed.
