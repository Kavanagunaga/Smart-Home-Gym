# E2 RX startup / first-abnormal-interrupt regressions

```bash
python3 tests/ethernet_e2_rx/run_tests.py
python3 tests/ethernet_e2_rx/run_console_tests.py
```

26 HAL/adapter cases and4 console cases pass. The runner inserts actual pinned HAL ReadData/UpdateDescriptor/IRQ and actual E2 adapter callbacks, RX/TX, startup and PHY scheduler functions into a host model. Masks come from installed N6 HAL/CMSIS; PHY decisions are compared with the actual pinned LAN8742_GetLinkState. The model supplies W1C behavior, both rings, packet arrivals, tail exclusion, pbuf references and TX completion. It does not emulate wire/cache behavior, MAC FIFO timing, exact RBU assertion cycles or packet-drop counters.

New cases cover immediate first polling before startup returns or logs, three entries before the exclusive tail despite OWN on the fourth, both-channel ring wrapping, RX during pending TX/MDIO, nonrecursive busy TX backpressure, deadlines/quarantine and PHY modes/link loss. Console tests cover unavailable UART without waiting, bounded pumping, wrap/order, terminal drain and explicit overflow failure.

Execute the startup negative control against the verified pre-patch source (expected0/1):

```bash
python3 tests/ethernet_e2_rx/run_tests.py \
  --source .backups/ethernet_e2_startup_baseline_20261118T081328Z_jl6lp9sh/before/ethernetif_e2.c \
  --service-source .backups/ethernet_e2_startup_baseline_20261118T081328Z_jl6lp9sh/before/eth_e2.c \
  startup_first_poll
```

This executes the old service function and fails with poll_calls=0 and three undelivered buffers. The corrected service drains/replenishes them before returning. These are host scheduling assertions, not physical timing measurements.

The tests cover observed CH0 RBU/AIS decoding/containment, polling both rings, overwritten fatal status, pbuf retention, RBU with four spare pool slots, normal empty reads, both-ring wrap/replenishment, allocator exhaustion/release, an abnormal IRQ during replenishment, normal TX, RBU coinciding with TX completion, immutable pre-HAL evidence, transient MAC callback evidence and an error flag arriving between the pre-HAL hook and HAL's own reads. The latter uses the explicitly labelled `after_hal=1` callback fallback.

To reproduce the old software defects against the unchanged E1 source previously used by E2:

```bash
python3 tests/ethernet_e2_rx/run_tests.py \
  --source platform/FSBL/eth_vis/Src/ethernetif_e1.c \
  rbu_containment channel1_drain fatal_history pool_lifetime \
  rbu_without_pool_exhaustion no_packet_is_not_error both_rings \
  pool_rebuild_after_release error_during_replenish tx_success tx_rbu_on_completion
```

Expected baseline result: **5/11 pass**, with six failures covering RBU containment, missing channel1 service, fatal history, both-ring service, an error during replenishment and TX success despite RBU. Three new recorder cases are applicable only to the private E2 source. This is an expected red reproduction, not an unaddressed passing-suite failure.

Host GCC, ASan and UBSan are used. Non-PIE linking keeps the fixture's static addresses representable in the real HAL's uint32 descriptor address fields; setup asserts that bound. Only host-model pointer-width/unused-stub warnings are suppressed. Production warning flags are unchanged. LeakSanitizer retains the established sandbox/ptrace exclusion; ASan/UBSan remain fatal. All files are temporary and no socket, network interface, debugger or hardware is accessed.

The new first-IRQ trace confirms startup starvation before any foreground poll. Tests verify removal of those software gaps; they do not guarantee lossless line-rate bursts with the unchanged small ring. A physical burst can still exhaust it during a short start-to-poll interval. Manual acceptance and updated source references are in `platform/FSBL/eth_e2/ETH_RX_STARTUP_REPORT.md`; descriptors/pools are not increased and no hardware is run.
