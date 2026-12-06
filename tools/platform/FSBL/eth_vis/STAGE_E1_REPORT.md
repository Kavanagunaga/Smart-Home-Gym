# Ethernet Stage E1 implementation record

Completed 2026-11-17. Build and host validation passed. The STM32, ST-LINK and Ubuntu network configuration were not operated by the implementation tools. PHY discovery, carrier, actual DMA/security permissions and packet delivery remain manual hardware acceptance gates.

## Result and isolation

E1 is a separate, hand-maintained Make configuration at `platform/FSBL/ranging_i3c_eth_vis/Makefile`, with its own sources, linker, objects and output artifacts. It retains `CONFIG_HW_X_NUCLEO_ARD` and adds `CONFIG_ETH_VIS_E1`. There is no CMake conversion or CubeMX regeneration. The original CubeIDE configuration is not extended or rewritten; select the new Make target or its separate VS Code workspace explicitly.

The service discovers the LAN8742 address through MDIO, verifies its model ID, waits for initial link/autonegotiation, configures the MAC for the negotiated mode, resolves the host through ARP and sends exactly **18 ASCII bytes**, `VL53L9_ETH_TEST_V1`, once per second. The supplied Python receiver replies with a separate diagnostic ACK, allowing UART to distinguish DMA submission/completion from actual host reception. An API return of zero alone is not delivery proof.

PD8 XSHUT stays low. The original TIM14/PG2 PWM remains enabled at PSC=0, ARR=15 and CCR1=8. The original initialization functions, I3C1 timing, I3C GPDMA directions and all Stage 1–4 source changes are retained. No ToF application, ranging driver, postprocessing or RTOS runtime is linked into E1. This stage does not validate simultaneous ranging and Ethernet.

## Verified Stage 4 backup

Backup directory:

`.backups/ethernet_e1_stage4_baseline_20261116T165536Z_x50_c4en/`

`stage4_complete.tar.gz` contains all **466** active baseline files: source, libraries, hidden IDE/debug configuration, `.ioc`, linker, tests, original ELF/BIN/MAP, object/dependency files and generated build metadata. Historical `.backups`, `.git` and Python caches were excluded. Members are sorted, gzip/tar timestamps and ownership normalized, and original file modes retained. Every archived member was hashed against `stage4_manifest.json`; all 466 current baseline files remain byte-identical. There are no modified or removed baseline files.

| Artifact | SHA-256 |
| --- | --- |
| Complete baseline archive | `dc2ff0c316760cb2b685faf257b691f5a6a73d51a8c30288dfbc18a5ae9fb050` |
| Original `platform/FSBL/ranging_i3c/vl53l9-nucleo-n657_FSBL.elf` | `829d8e562f2a316e1d1ef2f0d1fe19e466e8d195cba905db70ef9ff67e0ef556` |
| Original Stage 4 BIN | `69fcbf34e608bd7c25be5614cab20c13a6b67c39b8fbadb907f6ee9a8cd3f594` |

The directory also contains build logs, verification results, artifact hashes, tests, source changesets and a completion manifest. See `backup_info.json`, `artifact_hashes.json`, `verification.json`, `changeset.json`, `completion.json` and `SHA256SUMS`.

## Added source and configuration

| Location | Purpose |
| --- | --- |
| `platform/FSBL/eth_vis/Core/Src/main.c:123` | Private main overlay: install the ETH MPU map before cache setup; enter E1 instead of the ToF application. Original clock/peripheral initialization functions are unchanged. |
| `platform/FSBL/eth_vis/Core/Inc/stm32n6xx_hal_conf.h` | Private HAL configuration enabling ETH only for E1. |
| `platform/FSBL/eth_vis/Src/eth_board.c:10` | ETH-specific RISC slave and RIMC CID1 secure/privileged setup, readback, RMII pins, clocks and ETH IRQ dispatch. |
| `platform/FSBL/eth_vis/Src/eth_memory.c:11` | Device descriptors and Normal noncacheable payload/heap/pools, with D-cache retained and MPU readback. An unexpected active boot MPU is rejected, not replaced. |
| `platform/FSBL/eth_vis/STM32N657X0HXQ_eth.ld:48` | Variant-only memory carve-out, NOLOAD sections and linker assertions. Original linker is untouched. |
| `platform/FSBL/eth_vis/Src/ethernetif_e1.c:23` | Persistent descriptor rings, RX custom pbuf slots, TX bounce storage, PHY/link handling, DMA ownership and foreground polling. |
| `platform/FSBL/eth_vis/Src/ethernetif_e1.c:89` | E1-only TX: copy, submit, wait at most 20 ms for ownership return, inspect errors, release. Uncertain storage is quarantined until manual reset. |
| `platform/FSBL/eth_vis/Src/eth_e1.c:68` | ToF-reset/cache checks, static IPv4, ARP, exact UDP test, ACK verification and UART status service loop. |
| `platform/FSBL/eth_vis/Inc/eth_e1_config.h:4` | Proposed static addresses, ports, payload and E1 timing limits. |
| `platform/FSBL/eth_vis/Inc/lwipopts.h` | `NO_SYS=1`, raw API, IPv4/ARP/UDP/ICMP, timers and software checksums; no TCP, DHCP, IPv6, sockets or RTOS. |
| `platform/FSBL/eth_vis/Src/eth_e1_identity.c` | Stable locally administered unicast MAC derived from the read-only 96-bit UID. No OTP programming. Reject invalid UID data; verify MAC uniqueness manually on the test segment. |
| `platform/FSBL/ranging_i3c_eth_vis/Makefile` | Separate build and output directory; reuses unchanged common HAL/BSP/startup sources. |
| `ethernet-e1.code-workspace` | Separate ST extension RAM-debug configuration and explicit E1 build task. Original `.vscode/launch.json` is untouched. |
| `tools/ethernet_e1/udp_receiver.py` | Standard-library receiver, exact payload validation and diagnostic ACK. |
| `tools/ethernet_e1/verify_build.py` | Read-only ELF placement, vendor hash, original source/artifact and debug-isolation checks. |
| `tools/ethernet_e1/README.md` | Full manual network, UART, RAM-load, acceptance, diagnosis and rollback instructions. |
| `tests/ethernet_e1/` | Focused host tests and their instructions. |

The new overlay main differs from Stage 4 only at its include/application entry and pre-cache MPU setup. Its system clock, common clock, TIM14, I3C1/I3C2, GPIO, GPDMA, DCMIPP, UART and isolation functions are verified identical. The private HAL configuration enables ETH; the private linker reserves ETH memory. `stage4_to_e1_overlays.patch` records these differences. `source_changes.patch` records the custom additions, while `DEPENDENCIES.json` supplies per-file hashes for the unmodified vendor imports.

## Dependencies and official references

| Component | Pinned source |
| --- | --- |
| Matching STM32N6 HAL 1.4.0 ETH/ETH-ex, four source/header files | [ST HAL `d88071ed0adc1991a5daed6f20ab311f80bb33b7`](https://github.com/STMicroelectronics/stm32n6xx-hal-driver/tree/d88071ed0adc1991a5daed6f20ab311f80bb33b7) |
| LAN8742 `.c/.h` | [ST PHY `9f365d062b3cfae33859acd50e5df932e815b76a`](https://github.com/STMicroelectronics/stm32-lan8742/tree/9f365d062b3cfae33859acd50e5df932e815b76a) |
| lwIP 2.2.1 selected raw IPv4/UDP sources and public headers | [ST lwIP `07680c8172fa5fc135adefa3f7711c14f4938dc9`](https://github.com/STMicroelectronics/stm32-mw-lwip/tree/07680c8172fa5fc135adefa3f7711c14f4938dc9) |
| Board-specific bare-metal adapter reference | [NUCLEO raw UDP example `07d7c7a07865a0354e4ce271219669f3093f0ae5`](https://github.com/STMicroelectronics/stm32n6-classic-coremw-apps/tree/07d7c7a07865a0354e4ce271219669f3093f0ae5/Projects/NUCLEO-N657X0-Q/Applications/LwIP/LwIP_UDP_Echo_Server) |

Licenses and copyright notices accompany the imported components. The ST reference repository license matrix is retained under `licenses/`; details and hashes are in `DEPENDENCIES.json`. No working I3C/DMA HAL file was replaced. `stm32n6xx_hal_eth_ex.c` is required because the matching `HAL_ETH_Init()` calls `HAL_ETHEx_SetMTLConfig()`; importing only `eth.c` would not link.

Board pin/clock evidence is the installed CubeN6 v1.3.0 `Nx_UDP_Echo_Server/Core/Src/stm32n6xx_hal_msp.c:93` and the pinned raw example's `FSBL/LwIP/Target/ethernetif.c:387`. The reference and feasibility reports are in `.backups/ethernet_feasibility_review/`, including the additional `e1_security_revalidation.md`.

E1 configures only PF4 MDIO, PF7 REF_CLK, PF10 CRS_DV, PF11 TX_EN, PF12/PF13 TXD0/TXD1, PF14/PF15 RXD0/RXD1 and PG11 MDC, all AF11_ETH1, push-pull, no pull, high speed. These are disjoint from PC1/PH9 I3C1, PG2 AP_CLK, PD8 XSHUT and PD9 INTR. PG2's existing very-high-speed setting and GPIO security attributes are preserved. The ETH-only clock selector uses the existing 200 MHz HCLK and RMII; no PLL, bus prescaler or TIMPRES value is changed. The PHY supplies the distinct 50 MHz RMII reference on PF7.

## DMA, cache and security reasoning

ETH uses its internal DMA, not I3C GPDMA channels 3/4/5. RX and TX ownership are independent of the Stage 2/3 I3C transfer storage/cache helpers.

Descriptors have Device nGnRnE attributes. RX slots, TX bounce storage, lwIP heap and fixed pools have Normal noncacheable attributes. They are all explicitly isolated from cacheable ToF/CPU data. Payload stores complete before DMA submission, and a barrier follows DMA ownership return before CPU RX processing. Per-packet clean/invalidate is unnecessary for these noncacheable Ethernet regions; D-cache remains enabled elsewhere. NOLOAD storage is initialized explicitly after security setup, using word stores over Device descriptor memory.

The TX payload and HAL-retained `pData` are persistent. The stack-local TX config/list are consumed during submission by the pinned HAL; their payload addresses and packet pointer are retained. Source evidence: matching `stm32n6xx_hal_eth.c:1048`, `:3430`, `:3602`, and release/OWN checks at `:1490` before the callback at `:1532`. A failed/partial submission or timeout does not prove DMA quiescence: E1 latches a failure and never reuses that storage. The IRQ callbacks record RAM counters only; stack processing and logging occur in the foreground.

The secure Ethernet island is entirely within AXISRAM5. [RM0486 Rev 2 section 2.1.2/page 158 and Figure 1/page 160](https://www.st.com/resource/en/reference_manual/dm00769900.pdf) establish that ETH's AXI path reaches AXISRAM1–6. Installed `stm32n657xx.h:3324` defines AXISRAM5 secure base `0x342E0000`; AXISRAM6 starts at `0x34350000`.

ETH's register slave is assigned SEC|PRIV before its master is configured as CID1 SEC|PRIV, after the original common isolation setup. The readback must be master CID mask 2, master attributes 3 and slave attributes 3. No RISAF partitions are rewritten: RISAF4/5/6 protect NPU interconnect entry ports, not SRAM banks of the same number. [ST's RIF overview](https://wiki.st.com/stm32mcu/wiki/Security%3AResource_Isolation_Framework_%28RIF%29_overview_for_STM32N6) documents the default secure privileged CID1 access policy. Live boot-created partitions may impose additional rules, so source reachability/readback are not proof of successful hardware DMA. The first RISAF6 illegal-access record is retained in RAM because the HAL getter clears hardware flags.

Link loss after initial establishment, or a negotiated-mode change, deliberately stops this E1 test without rebuilding descriptor rings or recycling buffers. Initial absent link is handled normally. Restart after inspecting the diagnostics requires a manual reset. This restricted behavior avoids claiming an unverified DMA abort/recovery implementation and is unsuitable for continuous depth streaming.

## Build and linker results

Full forced build:

```bash
make -C platform/FSBL/ranging_i3c_eth_vis -B -j4 all
```

GNU Tools for STM32 14.3.1+st.2, Cortex-M55 secure, hard-float, GNU11/O3. Exit **0**, **zero compilation/link errors**, **two existing HAL warnings**, no new warning suppression. The warnings are in unchanged `platform/Drivers/STM32N6xx_HAL_Driver/Src/stm32n6xx_hal_dma_ex.c:2388` (`dest_q_node_info.nextnode_addr`) and `:4525` (`context_node`), both `-Wmaybe-uninitialized` and also present in the Stage 4 build.

Output: `platform/FSBL/ranging_i3c_eth_vis/vl53l9-nucleo-n657_ETH_E1.elf`, with matching `.bin` and `.map`.

| Artifact | SHA-256 |
| --- | --- |
| E1 ELF | `357bd9de4014d3cb952ddd00525b1f0190b22c6573855dc6d30cdf6001acb497` |
| E1 BIN | `0b34f20fcf709ee48e8487c9dd1ef79570aa6f7e45dd3c1f4a49e3cf3f900224` |
| E1 MAP | `9985fca20a38a259dce5e7959e22dd145fb17b0bd45930a3e6918c80798f2b14` |

GNU `size`: text **78,584**, data **120**, BSS **1,085,328** bytes. BSS includes the retained 800 KiB heap and 192 KiB stack reservations, not just live variables. Vector base remains **0x34180400**; E1 entry is **0x34191109**. Original boot/debug settings are unchanged.

| Reserved region | Actual linked use | Attributes |
| --- | --- | --- |
| `0x34300000..0x34301FFF` (8 KiB) | `.eth_desc` 384 bytes, exclusive end `0x34300180` | NOLOAD, Device nGnRnE, XN |
| `0x34302000..0x3431FFFF` (120 KiB) | `.eth_data` 66,688 bytes, exclusive end `0x34312480` | NOLOAD, Normal noncacheable, XN |

Both sections and all DMA payloads begin on 32-byte boundaries. TX payload is at `0x34302000`, RX slots at `0x34302600`, and lwIP heap at `0x34306F80`. Actual ETH section use is 67,072 bytes; the explicit reservation is 128 KiB. The original 800 KiB heap starts at `0x34200000` and ends at `0x342C8000`, below Ethernet. MAP/ELF inspection and linker assertions passed. The original linker, ELF, BIN and MAP remain unchanged.

## Host validation

| Check | Result |
| --- | --- |
| UID-derived MAC properties, determinism and invalid-input rejection | PASS, ASan/UBSan |
| Actual pinned lwIP ARP learning, Ethernet/IPv4/UDP bytes, ports and IP/UDP checksums | PASS, memory-only fake link |
| Production TX completion/partial-submit/timeout-wrap/MAC-error/missing-release/oversize/pending-fatal/during-TX-fatal cases | 8/8 PASS, ASan/UBSan |
| Python payload/peer rejection and localhost UDP/ACK integration | 5/5 PASS; loopback sockets only |
| Existing I3C asynchronous storage/cache regression suite | 27/27 PASS; source unchanged |
| ELF sections/symbols, vendor hashes, original debug settings, ten unchanged init functions and all 466 baseline files | PASS |

There are **15 E1 host checks**, plus **27 existing I3C checks**. Receiver loopback tests were run with socket permission after the sandbox rejected socket creation; no board/LAN packets or network setup were performed. LeakSanitizer is disabled for the C fixtures because of sandbox tracing; AddressSanitizer/UndefinedBehaviorSanitizer remain enabled and fatal. Host tests cannot establish physical link, peripheral timing, live DMA reachability or hardware security permissions.

## Manual acceptance, expected output and rollback

Follow **`tools/ethernet_e1/README.md`** in order. It includes exact Ubuntu inspection/conflict checks, a separate temporary NetworkManager profile, narrow firewall rules if needed, receiver/tcpdump commands, expected UART output, failure classification and cleanup. Proposed addresses are host **192.168.77.1/24**, board **192.168.77.2/24**, destination UDP **50000**, board source port **50001**; no gateway. They have not been declared conflict-free on the user's network.

After manual network setup, start:

```bash
python3 tools/ethernet_e1/udp_receiver.py --bind 192.168.77.1 --port 50000 \
  --expect-source 192.168.77.2
```

Open `ethernet-e1.code-workspace`, select **Ethernet E1: STM32N657 RAM (ST-LINK)**, review its E1 ELF path, and start only when ready to intentionally load/run on hardware. It preserves development RAM boot, secure Cortex-M55, SWD/AP1 and connect-under-reset; no automatic rebuild, external flash loader or option-byte operation is configured. Continue past `main` manually if stopped there.

Expected receiver line:

```text
UDP OK count=1 from=192.168.77.2:50001 bytes=18 payload='VL53L9_ETH_TEST_V1' ack_bytes=17
```

UART must show a valid PHY ID/address, negotiated speed/duplex, configured addresses, successful ARP/UDP and increasing `host_ack`, with PD8 zero, D-cache enabled and no DMA/RIF faults. The manual guide distinguishes PHY/MDIO failure, absent carrier, ARP failure, MAC/DMA failure and IP/UDP/ACK failure. Save the first failure record before a manual reset.

Rollback requires no source restoration: stop E1 and manually select the original `ranging_i3c` ELF through the original debug configuration. Remove only the temporary Ubuntu profile/address/rule added for E1. For disaster recovery, extract `stage4_complete.tar.gz` into a separate directory and verify it against `stage4_manifest.json` before intentionally restoring files. Do not overwrite the working tree merely to switch configurations.

No hardware download, debugger launch, firmware execution, Ubuntu interface change, permanent MAC write, `.ioc` regeneration, E2 packetization, depth GUI or dual-sensor integration was performed.
