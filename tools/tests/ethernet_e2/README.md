# E2 host validation

```bash
python3 tests/ethernet_e2/run_wire_tests.py
python3 -m unittest discover -s tests/ethernet_e2 -p 'test_*.py'
python3 tools/ethernet_e2/verify_build.py
```

The C fixture compiles the **actual production** serializer/snapshot code with ASan/UBSan. It tests CRC, wrong dimensions, snapshot immutability after source overwrite, reuse rejection, tick wrap, bounds and control validation. Python checks all eight emitted datagrams byte-for-byte against independently packed struct/zlib vectors and reassembles them in shuffled order. Fixtures deliberately include zero, negative zero, NaN payloads, infinities, sentinel and finite values. These are labelled synthetic fixtures, not measured images.

The 20 Python tests cover exact header/fragment layout, checksums, malformed lengths/fields/reserved bytes, complete-frame CRC, session/peer/frame separation, reordering/duplicates/conflicts/missing fragments, bit-preserving NumPy/binary storage, signaling NaNs, invalid masks, same-frame UART comparisons, center/ROI math, saved-data tamper rejection and native static plotting. The actual receiver loop is tested with an in-memory socket boundary, including START, file save, matching ACK and incomplete/absent sender deadlines. No NIC, socket connection, ST-LINK or ARM execution is used. Matplotlib exports only a temporary `TEST_FIXTURE_ONLY.png` during tests; it is removed afterward.

`verify_build.py` checks every baseline file/mode, original init functions and acquisition statements, deferred networking, ELF/MAP placement/ownership, expected sensor/DMA linkage, heap/stack, and debug boot settings. It cannot prove physical PHY/DMA behavior or the first real depth image; use the manual procedure in `tools/ethernet_e2/README.md`.

Existing regressions also pass unchanged:

```bash
python3 tests/i3c_async_lifetime/run_tests.py
python3 tests/ethernet_e1/run_tx_tests.py
python3 tests/ethernet_e1/run_core_tests.py
```

These provide 27 I3C and 10 E1 checks. ASan/UBSan are fatal. LeakSanitizer is disabled only for the established sandbox/ptrace limitation, as in E1; this does not disable address/undefined-behavior checks. Host GCC, NumPy and Matplotlib are required. If Matplotlib cannot write its default home cache, set `MPLCONFIGDIR` to a writable temporary directory.
