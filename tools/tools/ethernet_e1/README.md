Ethernet Stage E1 — manual build, RAM load and Ubuntu test

E1 transmits exactly `VL53L9_ETH_TEST_V1` (18 ASCII bytes, no NUL/newline) once per second over IPv4 UDP after link and ARP resolution. It holds the VL53L9CX in reset on PD8, retains TIM14/PG2 AP_CLK and does not call DAA, sensor initialization, depth processing or frame streaming. No RTOS, GUI or dual-sensor support is included.

The existing `ranging_i3c` configuration, sources, linker, `.ioc`, debug configuration and generated outputs are unchanged. E1 is a separate hand-maintained Make configuration and a separate VS Code workspace; it does not add or regenerate a CubeIDE configuration.

**Files and build**

Run from the project root:

```bash
make -C platform/FSBL/ranging_i3c_eth_vis -j4 all
```

The Makefile uses the existing GNU Tools for STM32 14.3.1+st.2 installation. `TOOLCHAIN_DIR=/path/to/bin` can override its location. Use `make -B` after changing compiler selection/options. This target never invokes the original build.

- Firmware: `platform/FSBL/ranging_i3c_eth_vis/vl53l9-nucleo-n657_ETH_E1.elf`
- Matching BIN/MAP: the same directory and basename.
- Private main/config/linker and Ethernet code: `platform/FSBL/eth_vis/`.
- Configuration: `platform/FSBL/eth_vis/Inc/eth_e1_config.h`.
- Pinned components/hashes: `platform/FSBL/eth_vis/DEPENDENCIES.json`.
- Manual VS Code workspace: `ethernet-e1.code-workspace`.
- Receiver: `tools/ethernet_e1/udp_receiver.py`; Python standard library only.

**Backup and rollback**

The complete pre-E1 Stage 4 project is archived in:

```text
.backups/ethernet_e1_stage4_baseline_20261116T165536Z_x50_c4en/
  stage4_complete.tar.gz
  stage4_manifest.json
  backup_info.json
```

All 466 archived members were individually checked against their SHA-256 manifest. The archive includes source, hidden configuration, tests, ELF, BIN, MAP, object/dependency files and build metadata; historical `.backups` archives and Python caches are excluded. Archive metadata is normalized for reproducibility.

Original Stage 4 ELF SHA-256:

```text
829d8e562f2a316e1d1ef2f0d1fe19e466e8d195cba905db70ef9ff67e0ef556
```

Rollback normally requires no file restoration: close the E1 workspace and use the original launch configuration with `platform/FSBL/ranging_i3c/vl53l9-nucleo-n657_FSBL.elf`. Manually load that ELF into RAM when returning to ranging. If a restoration is needed, first extract the archive into a separate directory, verify it against `stage4_manifest.json`, then restore the intended files. Do not extract over ongoing unrelated work. E1 has no persistent flash, option-byte or OTP changes to undo.

**Proposed development network**

| Endpoint | IPv4 | UDP port |
| --- | --- | --- |
| Ubuntu wired interface | `192.168.77.1/24` | Receives on 50000 |
| STM32 CN11 | `192.168.77.2/24` | Sends/receives on 50001 |

There is no gateway, DHCP or DNS. The MAC is a stable locally administered unicast address derived from the MCU UID; its first byte is `02`. UID is read, never programmed. Check the printed address for uniqueness on the chosen test LAN; the UID hash is not a global MAC allocation authority.

These are proposed settings, not a claim that the laptop's current network is conflict-free. No interface settings or live ARP probes were changed/run automatically during implementation. Use a dedicated wired link or isolated test switch. Leave the existing ToF wires and development-boot settings unchanged.

**Ubuntu: inspect first**

Identify the physical Ethernet/USB-Ethernet NIC connected to CN11. ST-LINK USB is the diagnostic serial/debug connection, not the Ethernet data interface.

```bash
ip -br link
ip -br -4 addr
ip -4 route
nmcli -f DEVICE,TYPE,STATE,CONNECTION device status
```

Replace the example interface below with the actual wired NIC. Do not choose Wi-Fi or a shared production interface.

```bash
IFACE=enp3s0
nmcli -g GENERAL.CONNECTION device show "$IFACE"
```

Record the previous connection name for rollback. Check that `192.168.77.0/24` is not already used on another interface or conflicting route. While the STM32 is not running E1, probe both proposed addresses on the intended live test segment if `arping` is available:

```bash
sudo arping -D -I "$IFACE" -c 3 192.168.77.1
sudo arping -D -I "$IFACE" -c 3 192.168.77.2
```

In duplicate-address-detection mode, replies indicate an address already in use. A command failure or absent carrier does not prove an address is free. Once E1 is running, a reply from its printed MAC at `.2` is expected. If the subnet conflicts, choose an unused isolated subnet, edit only `eth_e1_config.h`, rebuild E1 and use matching receiver/settings.

**Ubuntu: apply a temporary profile manually**

For a NIC managed by NetworkManager, the following creates a new test profile without overwriting an existing profile. Bringing it up intentionally replaces the active connection on that chosen NIC; other interfaces remain separate.

```bash
sudo nmcli connection add type ethernet ifname "$IFACE" con-name vl53l9-e1 \
  connection.autoconnect no ipv4.method manual ipv4.addresses 192.168.77.1/24 \
  ipv4.never-default yes ipv6.method disabled
sudo nmcli connection up vl53l9-e1 ifname "$IFACE"
ip -4 addr show dev "$IFACE"
ip -4 route get 192.168.77.2
```

The route should use the selected NIC with source `192.168.77.1`. Do not add a gateway or change the system default route. If the NIC is unmanaged, use your existing network manager, or manually add only the test address with `sudo ip address add 192.168.77.1/24 dev "$IFACE"` and bring the NIC up; do not flush existing addresses.

Inspect the firewall if required:

```bash
sudo ufw status verbose
```

For an active UFW policy blocking the test, add only the needed incoming rule:

```bash
sudo ufw allow in on "$IFACE" from 192.168.77.2 to 192.168.77.1 port 50000 proto udp
```

The optional ACK returns to board UDP/50001; restrictive outbound policies must also allow that flow. Do not disable the firewall globally. To capture the actual boundary:

```bash
sudo tcpdump -ni "$IFACE" -vv -X 'arp or (udp and (port 50000 or port 50001))'
```

**Start the receiver and UART monitor**

From the project root:

```bash
python3 tools/ethernet_e1/udp_receiver.py --bind 192.168.77.1 --port 50000 \
  --expect-source 192.168.77.2
```

It waits indefinitely by default. `--count 10 --timeout 30` is useful for a finite test. It rejects any wrong peer or payload, prints exact accepted bytes and replies with `VL53L9_ETH_ACK_V1` to the board's source port. That 17-byte ACK is an E1 diagnostic confirmation, not a depth protocol.

Expected output, with counters changing:

```text
LISTEN bind=192.168.77.1 port=50000 expect_source=192.168.77.2
UDP OK count=1 from=192.168.77.2:50001 bytes=18 payload='VL53L9_ETH_TEST_V1' ack_bytes=17
UDP OK count=2 from=192.168.77.2:50001 bytes=18 payload='VL53L9_ETH_TEST_V1' ack_bytes=17
```

Use the existing working ST-LINK serial port at 115200, 8N1. E1 uses that same UART; no binary payload is placed on UART. Choose the actual device under `/dev/serial/by-id/` or the already validated port rather than assuming a tty number.

**Manual RAM-load debugging**

1. Keep the board's existing development RAM-boot selection. Connect the normal ST-LINK USB and CN11 Ethernet cable. No sensor rewiring or clock/jumper change is needed.
2. In VS Code, use **File → Open Workspace from File** and open `ethernet-e1.code-workspace`.
3. Build with the command above or the workspace's **Build Ethernet E1 only** task. It has no flash action.
4. Select **Ethernet E1: STM32N657 RAM (ST-LINK)** in Run and Debug. Inspect that its program is the E1 ELF above.
5. Start that configuration manually. It uses the installed ST extension, SWD/AP1, Cortex-M55 secure and connect-under-reset. There is no prebuild/prelaunch task, external flash loader, signing step or option-byte command. The ELF contains the intended RAM load addresses; no hardcoded PC override is used.
6. If the debugger stops at `main`, press Continue. This is the point at which you intentionally execute E1 on hardware. No debugger/download/run was started by the implementation tools.

The vector stays at `0x34180400`; stack/heap reservations remain 192/800 KiB. E1 adds its own NOLOAD descriptor and packet sections, initialized by firmware. Use the matching new ELF and symbols together.

**Expected UART sequence**

Addresses/IDs/MAC below are templates, not a hardware measurement:

```text
[E1] ETH1/LAN8742/lwIP raw UDP ONLY; no ToF/DAA/streaming
[E1 MEM] entry_mpu=0x00000000 mpu=0x00000005 dcache=1
[E1 MEM] desc=... Device data=... Normal-NC
[E1 MPU] region=0 RBAR=0x34300001 RLAR=0x34301FE1
[E1 MPU] region=1 RBAR=0x34302001 RLAR=0x3431FFE3
[E1 ToF] XSHUT=0 TIM14 PSC=0 ARR=15 CCR1=8; clock remains enabled
[E1 RIF] ETH1 master_cid_mask=0x2 master_attr=0x3 slave_attr=0x3
[E1 MEM] initializing reserved NOLOAD descriptor/packet storage
[E1 MAC] 02:XX:XX:XX:XX:XX locally-administered UID-derived; no OTP writes
[E1 MAC] HAL_ETH_Init rc=0 error=0x00000000 HCLK=200000000 ... GPIO_security_ok=1
[E1 PHY] address=<discovered> id=0x0007C13<revision>
[E1 IP] static=192.168.77.2 mask=255.255.255.0 gateway=none host=192.168.77.1 UDP=50001->50000 ... NO_SYS=1
[E1 LINK] up speed=100Mbps duplex=full
[E1 ARP] waiting for 192.168.77.1 request_rc=0
[E1 UDP] send=1 rc=0 bytes=18 dst=192.168.77.1:50000 payload=VL53L9_ETH_TEST_V1 (delivery requires host ACK)
[E1 UDP] host_ack=1 (Ubuntu receiver confirmed exact payload)
```

ARP output can be absent if the host is already resolved. Link may initially report down/negotiating; E1 waits for initial link. Valid 10 Mbit/half-duplex negotiation is reported rather than silently forced, although 100 Mbit/full duplex is preferred. Periodic STATUS/DMA lines report counters/error registers.

**Failure diagnosis**

| Observation | Boundary to investigate |
| --- | --- |
| No E1 UART banner | Confirm E1 ELF, correct serial port and Continue past `main`; check development RAM boot/debug connection. |
| MPU STOP before MAC initialization | An unexpected active boot MPU or failed MPU readback was detected. Use reset/development boot and retain the register output; do not disable D-cache or overwrite boot permissions speculatively. |
| ETH RIF readback differs from CID mask 2/attributes 3 | ETH register security/lock/trusted-domain configuration. E1 stops before starting network DMA. |
| HAL_ETH_Init timeout | MAC reset/clock path: check printed HCLK/CCIPR2, board/PHY power and expected PHY-derived 50 MHz PF7 reference. PG2 AP_CLK is independent. |
| PHY init/read error or invalid model ID | MDIO/MDC, PHY power/reset/reference and address discovery. The firmware does not substitute a guessed PHY address. |
| Link down/negotiating, no PHY error | Carrier/cable/Ubuntu NIC or peer negotiation. Link LEDs alone do not establish IP/UDP operation. |
| Link up, repeated ARP waiting | Host `.1` address/NIC/route, a conflicting subnet, or missing ARP responses. Inspect both directions with tcpdump. |
| UDP rc=0, no receiver/ACK | DMA completion is not end-to-end delivery. Check bound receiver, incoming firewall and capture of UDP/50000. |
| Receiver OK but board ACK count remains zero | Check outgoing ACK/50001, reverse route/firewall and board receive/DMA diagnostics. |
| TX ERROR/quarantined, DMA fatal error, or RIF fault | Save the first descriptor/HAL/DMA/RISAF record. The retained buffers will not be reused; inspect before a manual reset. |
| Duplicate board-IP warning | Another MAC advertised `.2`; resolve the conflict before retrying. |

For this isolated E1 stage, losing an already established link or changing its negotiated mode stops the test and retains DMA storage until a **manual reset**. No speculative descriptor rebuild/recovery is attempted. An initial absent link is handled without that stop. Fatal TX errors also require manual reset. Blocking PHY calls and the 20 ms TX wait are deliberate E1-only behavior with ranging inactive; this adapter is compile-guarded and must not become a continuous-streaming implementation.

RISAF fault capture preserves the first snapshot in RAM because the HAL getter clears its hardware flags. Physical DMA reachability and live boot-filter permissions still require the manual test: source documentation establishes ETH access to AXISRAM1–6, while firmware verifies ETH master/slave configuration and logs memory/DMA faults. No memory firewall partition, OTP or option byte is reprogrammed.

**Acceptance and cleanup**

Accept E1 only after exact 18-byte UDP messages are observed repeatedly, host ACKs increment, PD8 remains zero, D-cache remains enabled, and no DMA/RIF errors occur. Record the printed MAC, PHY ID/address, speed/duplex and relevant error/status counters. Hardware acceptance has not been performed automatically.

Stop the receiver with Ctrl+C. To remove the temporary NetworkManager profile manually:

```bash
sudo nmcli connection down vl53l9-e1
sudo nmcli connection delete vl53l9-e1
```

Then reactivate the previously recorded profile on that NIC if there was one. If an unmanaged-NIC address alias was used, remove only that alias: `sudo ip address del 192.168.77.1/24 dev "$IFACE"`. Remove any test-only firewall rule you added. Return to the untouched Stage 4 ELF through the original workspace/launch configuration when resuming ranging.
