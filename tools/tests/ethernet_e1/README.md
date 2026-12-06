E1 host checks

These tests do not execute ARM firmware, connect ST-LINK or change interface settings.

```bash
python3 tests/ethernet_e1/run_core_tests.py
python3 tests/ethernet_e1/run_tx_tests.py
python3 -m unittest discover -s tests/ethernet_e1 -p 'test_receiver.py'
```

The first command checks UID-derived unicast/local MAC properties and compiles the target's actual pinned lwIP core with a fake link boundary. It verifies ARP learning, complete Ethernet/IPv4/UDP output, source/destination ports, the exact 18-byte payload and software checksums. This is memory-only; it opens no socket.

The TX fixture extracts the production E1 transmit function and free callback. Eight cases check completion, partially failed submission, timeout through tick wrap, MAC error, missing release, oversize rejection and DMA faults before/during transmission. Failed/uncertain buffers must remain unchanged and unusable. ASan/UBSan findings are fatal. LeakSanitizer is disabled because the sandbox tracer prevents it and this fixture allocates no heap memory.

The five Python tests validate payload/peer rejection and an end-to-end receiver/ACK exchange **only on 127.0.0.1**, using an ephemeral port. They need permission to create localhost sockets; a restrictive sandbox can reject them with EPERM. They never bind the development NIC or send to the STM32.

After building E1, inspect ELF placement, vendor hashes, unchanged peripheral functions and baseline integrity:

```bash
python3 tools/ethernet_e1/verify_build.py \
  --baseline-manifest .backups/ethernet_e1_stage4_baseline_20261116T165536Z_x50_c4en/stage4_manifest.json
```

This checks all original 466 project files when the baseline manifest is supplied, verifies the vector/heap/stack and exclusive NOLOAD Ethernet regions from the ELF, confirms no ToF or RTOS runtime was linked, and checks that E1 debug settings preserve the original boot/debug options. It does not establish live PHY, interconnect/firewall or DMA behavior; those require the manual test in `tools/ethernet_e1/README.md`.

The existing `python3 tests/i3c_async_lifetime/run_tests.py` regression suite remains separate and unchanged.
