# Asynchronous I3C transfer lifetime regression tests

Run from the project root:

```sh
python3 tests/i3c_async_lifetime/run_tests.py
```

The runner compiles the **actual** `interface/vl53l9/vl53l9_platform.c`, using the real VL53L9 public headers and a host-only STM32 HAL boundary. It needs host GCC with AddressSanitizer and UndefinedBehaviorSanitizer. Each scenario runs in a fresh process with a five-second deadline; binaries live in a temporary directory and are removed automatically. No board, ARM executable, firmware download, target debugger or physical peripheral is accessed.

The default run enables ASan stack-use-after-return detection and makes all ASan/UBSan findings fatal. Select cases by name, or use `--no-sanitize` to run the behavior checks without sanitizer instrumentation. `--source PATH` substitutes a saved pre-change platform source for reproducing the original failures, including files without a `.c` extension.

The 27 scenarios retain the Stage 2 lifetime and serialization checks and add Stage 3 cache ownership. Read destinations are prepared with their entire exclusive padded allocation before DMA and explicitly finished after hardware stops. Each persistent control word is cleaned over its owned 32-byte line. Tests cover alignment, capacity/pointer overflow, unprepared or mismatched destinations, rejection before descriptor submission, completion versus discard/error/abort cleanup, cancellation before submission, partial-start failure, and preserved error codes.

The cache/RAM model uses the actual 13,608-byte receive length and a 14,848-byte padded raw allocation. CPU-dirty data and DMA-visible backing RAM are separate. It simulates dirty eviction during DMA, post-DMA invalidation, DSS/status writes after completion and a second buffer reuse. Dirty neighboring guards and another CPU-owned raw buffer must remain intact. It verifies that post-RX maintenance invalidates without cleaning stale CPU data over new DMA data. The model tests software ordering and ownership; it does not emulate a real Cortex-M55 cache.

To reproduce the missing cache preparation in saved Stage 2 code, use `--source PATH --baseline-cache-stubs cache_prepare cache_model`. This explicit test-only option supplies compatibility functions because those APIs did not exist in Stage 2: prepare only records the buffer, and finish models the existing application's post-DMA invalidation. Thus corruption is reproduced even with Stage 2's existing post-invalidate. The saved production code is not edited. Both behavior tests must fail on that baseline. Never use compatibility stubs for a normal passing run.

The fake boundary deliberately matches installed HAL behavior that matters here: `HAL_I3C_AddDescToFrame()` replaces the context and descriptor pointers before busy validation, and asynchronous receive retains a control/context/descriptor while DMA runs. Completion and error cleanup are simulated explicitly by each scenario. The tests do not claim to verify the entire HAL, DMA interrupt timing, cache coherency, wire protocol, sensor behavior, clock or hardware performance. Those still require the isolated single-sensor hardware regression.
