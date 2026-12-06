# E2 Ethernet receive-DMA investigation — 2026-11-18

The user's real E2 image is validated: frame1, 9072 bytes, 8/8 fragments, CRC32=A67D501B, center506.6 mm, ROI520.1 mm, host ACK and stopped sensor FSM2/command0. The reported Ethernet status identifies **RX channel0 buffer-unavailable**, without the fatal-bus-error bit. It does not invalidate that complete CRC-verified transmitted image.

This patch fixes two demonstrated software defects and adds first-event evidence/containment. **It does not claim to have identified or eliminated the historical CH0 starvation trigger.** That trigger was not recorded and cannot be recovered from the final counters. A manual run of the diagnostic build is required before choosing a timing/service-window correction or proceeding to E3.

## Exact pinned definitions and error history

HAL remains the unmodified revision `d88071ed0adc1991a5daed6f20ab311f80bb33b7` in `platform/FSBL/eth_vis/DEPENDENCIES.json`.

| Observed value | Installed definition / interpretation |
| --- | --- |
| `hal=0x00000010` | `HAL_ETH_ERROR_DMA_CH0`, `.../Inc/stm32n6xx_hal_eth.h:1081`. Generic `HAL_ETH_ERROR_DMA` is **0x08**, at line1080. |
| `dma & 0x00000080` | `ETH_DMACxSR_RBU`: Receive Buffer Unavailable, `platform/Drivers/CMSIS/Device/ST/STM32N6xx/Include/stm32n657xx.h:15602–15604`. |
| `dma & 0x00004000` | `ETH_DMACxSR_AIS`: Abnormal Interrupt Summary, CMSIS lines15581–15583. Thus 0x4080=RBU|AIS. |
| `dma & 0x00001000 == 0` | FBE/Fatal Bus Error is absent from this reported status, CMSIS lines15587–15589. |
| `mac=0` | No MAC error in this final handle field; by itself this is not a history because HAL clears `MACErrorCode` after its callback. |
| `irq_err=4` | Four adapter error callbacks, not a hardware packet-drop or descriptor-loss count. |

The exact HAL IRQ handler (`.../Src/stm32n6xx_hal_eth.c:1975–2140`) snapshots both channel status/enable registers, acknowledges RI/TI first, ORs CH0 into `ErrorCode` at2073, **assigns** the latest masked CH0 DMA status at2089–2091, acknowledges RBU/AIS by W1C at2094–2095, then calls the adapter. Nonfatal RBU leaves the HAL state started. The channel1 branch can overwrite the same `DMAErrorCode` field. `ErrorCode` is an OR history since initialization; `DMAErrorCode` is not an accumulated history. MAC callback status is explicitly zeroed at2161. The original error callback only incremented a counter and saved none of these first-event details.

Consequently the old log proves that a reported CH0 abnormal event included RBU. It cannot tell the first event's phase, ring ownership, service gap, pool state or whether an earlier different nonfatal status was overwritten.

The archived starting UART log additionally shows tx=10, rx=8, irq_rx=8, irq_tx=10, irq_err=4, state=64 and raw CH0 status0x404 at the final print. CMSIS defines 0x400 as ETI/Early Transmit Interrupt (lines15593–15595) and0x4 as TBU/Transmit Buffer Unavailable (lines15608–15610); these final live bits are separate from the last masked RBU/AIS handle value and are not four lost-packet counters. No first-IRQ record exists in that old log. Its original 10738 bytes are retained as `e2_uart_before.txt` beside the backup; the live workspace `e2_uart.txt` was emptied externally during work and was not overwritten/restored by the agent.

## RX ownership and why pool-empty can be zero

HAL enables both RX queues and maps queue0→DMA0 and queue1→DMA1 (`hal_eth.c:3168–3178`). `HAL_ETH_Start_IT()` initializes four descriptors per ring, sets interrupt mode and starts both channels, then resets `RxOpCH=0` (`:785–830`). The old foreground poll never selected channel1.

`HAL_ETH_ReadData()` uses **only caller-selected `RxOpCH`** (`:1084`). For a CPU-owned completed descriptor it links its old buffer into a custom pbuf, clears the descriptor's software backup pointer, and updates/rebuilds descriptors (`:1109–1181`). `ETH_UpdateDescriptor()` (`:1207–1284`) requests a replacement buffer, sets OWN/BUF1V/IOC, executes a barrier and updates the RX tail. This is where normal replenishment/resumption happens; the error callback itself does not return descriptor ownership.

The unchanged custom allocator marks a slot in use while attached to DMA or held by an application pbuf. HAL obtains a replacement **before** returning the old pbuf to the application. The custom free callback releases only the old pbuf's slot. The host tests exercise retained pbufs, verify their payloads are never reattached to live descriptors, and demonstrate rebuilding a pending descriptor after held slots are released. No lifetime/cache defect was demonstrated in this path.

`rx_pool_empty` counts **failed allocator calls**, not completed descriptors, available hardware buffers or instantaneous free RAM. Four descriptors on channel0 can all be CPU-owned while channel1 owns four buffers and four additional pool slots are free. If the foreground has not called ReadData/replenishment, DMA still has no available descriptor on channel0 and can raise RBU without the allocator ever being called or failing. The model reproduces RBU|AIS with exactly that pool state. Conversely, zero failed allocations alone does not prove free slots existed at the real event; the new first record measures them.

The HAL receive-complete ISR callback only counts/signals; it performs no ReadData/replenishment or lwIP work. `RxCH` is set only around that callback and cleared before leaving HAL (`:1993–2004`, `:2014–2025`); it is not a persistent foreground channel selector. The patch explicitly polls both rings by `RxOpCH` with bounded budgets of four each.

## E2 traffic and ranked remaining explanations

Eight outbound fragments consume **TX**, not RX descriptors. E2 already calls foreground service between fragments, so this was not eight entirely unserviced sends. However the blocking TX wait, per-fragment UART output, the session printf inside the UDP receive callback, link-start UART output and PHY MDIO calls can delay RX service. The unchanged host sends START every0.5 s until its first fragment, then a complete-frame ACK; ARP and unrelated broadcast/multicast/IP traffic also reach the MAC. Repeated STARTs queued during ARP resolution are a possible burst, not an observed fact from the old log.

| Ranked explanation | Discriminating first-record evidence |
| --- | --- |
| Service delay during startup/UART/TX/MDIO allows a ring to exhaust | CH0 has no OWN descriptors at its current cursor, spare pool slots, and a phase/poll-gap compatible with the blocking interval. Correlate with UART and a manual packet capture. |
| A pending replacement/retained pbuf or tail/current condition stalls replenishment | Pending build count, slot mask, descriptor backup pointers and hardware current/tail differ from the simple free-pool/full-ring pattern. |
| Earlier nonfatal error differs from the final RBU status | First raw CSR/callback fields retain that first error before later status overwrites. |

The independently confirmed unserviced-channel1 defect is fixed, but **it is not evidence that channel1 caused the observed channel0 RBU**. Ring size, RX pool size, UART behavior, TX scheduling, clocks and PHY timing are not changed speculatively.

## What was and was not lost; old fail-stop behavior

The matching full-frame CRC, complete fragment set and matching same-frame UART values prove the 9072 depth bytes arrived intact. The sensor's intentionally drained second raw frame in E2 was never a requested network frame. No evidence shows a descriptor pointer was corrupted or permanently lost; the original code can rebuild descriptors and resume reception, consistent with the eventual host ACK.

Read-only revalidation of the existing `captures/ethernet_e2/session_c75efc6c_frame_0000000001/` confirms raw/NumPy/metadata agreement, shape42×54, exactly9072 sample bytes and CRC=A67D501B. Its center/ROI text remains506.6/520.1 mm. Existing captured files were not changed.

RBU can stall ingress while packets remain queued, or contribute to later FIFO/drop events. Neither four callbacks nor rx_pool_empty=0 determines whether/how many background packets were dropped. No DMA/MTL missed counters or packet capture were supplied. Their N6 read-clear semantics were not verified, so the patch deliberately does not add potentially destructive counter reads. Exact historical ingress loss remains unknown.

The old `ethernetif_e1_failed()` and TX wait tested FBE only. Therefore RBU continuing through E2 DONE **was permitted by the actual code**, despite earlier documentation's broader DMA-error fail-stop wording. That wording was too broad. A separate regression also demonstrates that a fatal status overwritten by a later other-channel nonfatal status can evade an FBE-only field test; this is a containment defect, not an assertion that it occurred in the user's CH0-only log.

## Isolated changes

Only the active E2 build is changed. E1 sources/configuration/ELF and all Stage4 sources remain intact.

- New `Src/ethernetif_e2.c`: private copy of the validated adapter; select and drain both RX channels, latch any abnormal callback, retain first callback's status, capture the first IRQ in RAM, and prevent dispatch/reuse if an abnormal IRQ preempts replenishment or TX completion.
- New `Src/eth_board_e2.c`: byte-equivalent to E1 board setup except the diagnostic header and one RAM recorder call before `HAL_ETH_IRQHandler()`.
- New `Inc/eth_rx_diag.h`: diagnostic API and phase identifiers.
- `platform/FSBL/ranging_i3c_eth_e2/Makefile`: select private board/adapter through the existing E2 Src list, while continuing to reuse unchanged E1 memory/identity/HAL/lwIP/linker components.
- `Src/eth_e2.c`: dump the retained first record before the existing terminal assert. No capture, frame/snapshot, UDP/header/CRC or ranging sequence is changed.
- New `tests/ethernet_e2_rx/` plus this report and the manual-guide link.

**Policy is now explicitly conservative:** any HAL Ethernet error callback, including RBU, latches stop. It does not clear errors, suppress RBUE/AIE or pretend to recover. In-flight TX retains its persistent bounce buffer; no new TX or RX dispatch is started after foreground guards observe the latch. This is foreground containment, not an instantaneous DMA abort. Existing terminal IRQ disable occurs only after preserving/printing fault evidence and requires manual reset.

The confirmed channel-coverage and error-containment bugs are corrected. The smallest historical-CH0 timing correction remains conditional on the first trace: defer/drain around a demonstrated blocking interval, or fix demonstrated ring ownership/tail handling. Do not insert recursive lwIP polling into the active synchronous TX function: RX processing can itself transmit ARP/ICMP and requires an explicit ownership design. No such speculative scheduling or E3 work is included here.

## First-event output and interpretation

The recorder normally runs **before HAL** acknowledges the first abnormal IRQ. It saves both raw CSR/IER registers, MACISR, HAL state/error fields, RX current/tail/indices/build counts, every descriptor's OWN/DESC3/backup pointer, pool in-use mask, TX state and timestamp/phase. It reads no MACRXTXSR or unverified read-clear drop counter. It publishes `valid` last with a barrier; the immutable record is printed once in the foreground and remains in RAM.

If a hardware error arrives between the pre-hook's reads and HAL's own reads, the first error callback forces a fallback snapshot marked **after_hal=1**. In that case raw flags may already be cleared; the retained first callback codes identify the event. The race is covered by a regression. The fallback never labels post-acknowledgment registers as original pre-HAL flags.

UART templates (not a new hardware observation):

```text
[E2 ETH FIRST] irq=<n> t_ms=<n> phase=<n> poll_gap_ms=<n> tx_busy=<0/1> rx_op_ch=<0/1> slots=<n>/12 mask=<hex>
[E2 ETH FIRST] poll_calls=<n> last_poll_ms=<n> start_call_ms=<n>
[E2 ETH FIRST] after_hal=<0/1> state=<hex> hal_at_capture=<hex> dma_at_capture=<hex> MACISR=<hex> callback_state=<hex> hal=<hex> dma=<hex> mac=<hex> stop_latched=1
[E2 ETH FIRST] ch=0 CSR=<hex> IER=<hex> own=<hex> rx_idx=<n> build_idx=<n> pending=<n> current=<hex> tail=<hex>
[E2 ETH FIRST] ch=0 desc=0 DESC3=<hex> buffer=<hex>
... remaining descriptors and channel1 ...
[E2 STOP] <reason>; no further frame/capture attempts. Reset manually.
```

Phases: 0=outside adapter (including application UART), 1=HAL RX poll/replenishment, 2=lwIP input/receive callback, 3=TX submission, 4=TX completion wait, 5=link routine (including startup, UART/netif work and MDIO). `poll_gap_ms` is since poll **entry**, not last successful replenishment or maximum historical gap; when poll_calls=0 it is since MAC start call. A small gap inside phase1 does not prove buffers were replenished. Descriptor/DMA observations are not globally atomic because hardware may progress during reads; use all fields and phase together.

## Build, tests and memory

Full forced E2 build: **zero errors**, the same two existing HAL DMA warnings at `stm32n6xx_hal_dma_ex.c:2388` and4525. GNU size: text177216, data9244, BSS1096684 bytes, an increase of2128 text and236 BSS bytes over the validated E2 baseline; data size is unchanged.

First raw record is196 bytes, first callback record16 bytes; other added flags/timestamps account for the small remaining RAM increase. These are CPU-only BSS. DMA descriptor use remains384 bytes, Normal-NC Ethernet data66688 bytes, 128 KiB island reservation, 800 KiB ToF heap and192 KiB stack. No linker/MPU/cache/security/DMA-channel/descriptor-count/pool-count change was made. Vector remains0x34180400; new E2 entry0x341A3831. Original clock/GPIO/I3C/TIM14 init and Stage1–4 sources pass unchanged-source checks.

14 focused RX/IRQ tests pass under ASan/UBSan using actual pinned HAL code. The original adapter produces the expected red result, 5/11 pass. Existing E2 Python20, C/Python wire3, I3C27 and E1 TX/core10 checks pass. The ownership/register model validates software behavior, not physical timing/drop counts.

ELF: `platform/FSBL/ranging_i3c_eth_e2/vl53l9-nucleo-n657_ETH_E2.elf`.

SHA-256: `02f1e9c1299477ae3983781ecdee590afc91c1d22618f7b17c897ebb8be7fd7e`.

Verified pre-change backup (1121 members, including validated E2 source/output and saved files): `.backups/ethernet_e2_rxfix_baseline_20261118T071531Z_akvn__k0/validated_stage4_e1_e2_complete.tar.gz`, SHA-256 `83869e9d2afaadfcd6ab1afbbb2190a68e4f66201ff186cd99997d5c3f068e04`. Manifest, diffs, build/test logs and artifact hashes are beside it. Earlier backups are retained unchanged.

## Manual validation before E3

1. Keep the validated sensor/network/boot setup. Start a fresh UART log and the unchanged E2 receiver, as in `tools/ethernet_e2/README.md`; optionally capture ARP/UDP on the Ubuntu NIC manually with tcpdump. No network setup or traffic was performed automatically.
2. Build using `make -C platform/FSBL/ranging_i3c_eth_e2 -j4 all`. Open the existing `ethernet-e2.code-workspace`, inspect the E2 ELF and manually RAM-load/continue. No automatic download/debugger run was performed.
3. If no abnormal event occurs, require normal DAA/calibration, sensor stop, full 8-fragment/9072-byte frame, same-frame UART/CRC match and ACK, plus zero HAL/DMA/MAC/error callbacks. A new scene/run has its own frame CRC; it need not repeat A67D501B.
4. If RBU recurs, E2 may intentionally stop before completing the image. Save **every E2 ETH FIRST line** and surrounding UART, plus the packet capture if available. Do not clear counters, automatically retry, increase pool/ring sizes or proceed to E3. Check after_hal, channel, OWN mask/current/tail, pending builds, slots, phase and poll_calls/gap before selecting a timing correction.
5. Full-frame delivery and all-receive-path health are separate acceptance conditions. First-event evidence is required to close the historical CH0 cause; repeated clean runs alone do not establish which old blocking interval caused it.

Rollback: extract the verified validated-E2 archive elsewhere and manually point a separate RAM launch's program/image/symbol paths to its saved validated E2 ELF. The current build produces the diagnostic variant. For source rollback, also move the two added private board/adapter `.c` files outside E2's `Src/*.c` selection before restoring the old Makefile; otherwise both old and private implementations would be linked. Do not restore the old Makefile alone. Stage4 and E1 can still be selected directly through their unchanged configurations/ELFs. No flash, option-byte/OTP, `.ioc`, RTOS, profile, clock or E3 changes were made.
