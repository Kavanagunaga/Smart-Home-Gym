"""Load the live NPU ELF into SRAM and stream the ST-LINK UART."""

import argparse
from contextlib import ExitStack
from datetime import datetime
from pathlib import Path
import sys
import tempfile
import time


sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "npu_golden_test"))
from run_golden import choose_uart, debugger_arguments, open_uart, start_server, subprocess_log


def gdb_commands(port):
    return f"""set pagination off
set confirm off
set remotetimeout 15
target remote 127.0.0.1:{port}
monitor reset
load
set $sp = *(unsigned int *)0x34180400
set $pc = Reset_Handler
hbreak *HardFault_Handler
thbreak *main
continue
if ((unsigned int)$pc & 0xfffffffe) != ((unsigned int)&main & 0xfffffffe)
  printf "Stopped before main at PC=0x%08x, CFSR/HFSR below\\n", $pc
  x/2wx 0xe000ed28
  info registers
  quit 2
end
delete breakpoints
detach
"""


def capture(read_uart, gdb, log, seconds):
    boot_deadline = time.monotonic() + 120
    end = None
    with log.open("wb") as uart_log:
        while True:
            now = time.monotonic()
            code = gdb.poll()
            if code is not None and code != 0:
                raise RuntimeError(f"GDB exited with status {code}")
            if code is not None and end is None:
                print("RAM load complete. Streaming UART. Press Ctrl-C to stop logging.", flush=True)
                end = now + seconds if seconds else float("inf")
            if code is None and now >= boot_deadline:
                raise RuntimeError("timed out waiting for startup at main")
            if end is not None and now >= end:
                return

            if data := read_uart():
                uart_log.write(data)
                uart_log.flush()
                sys.stdout.buffer.write(data)
                sys.stdout.buffer.flush()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--elf", type=Path, required=True)
    parser.add_argument("--log-dir", type=Path, default=Path("build/runs"))
    parser.add_argument("--seconds", type=float, help="Stop logging this many seconds after RAM load")
    parser.add_argument("--connect", type=int, metavar="PORT", help="Reuse a local GDB server waiting for a client")
    parser.add_argument("--probe-serial", help="ST-LINK probe serial number")
    debugger_arguments(parser)
    args = parser.parse_args()
    if not args.elf.is_file():
        parser.error(f"ELF is missing: {args.elf}")
    if args.seconds is not None and not args.seconds > 0:
        parser.error("--seconds must be positive")
    if args.connect is not None and not 1 <= args.connect <= 65535:
        parser.error("--connect must be a valid TCP port")

    args.log_dir.mkdir(parents=True, exist_ok=True)
    logs = Path(tempfile.mkdtemp(prefix=datetime.now().strftime("%Y%m%d-%H%M%S-"), dir=args.log_dir)).resolve()
    try:
        with tempfile.TemporaryDirectory(prefix="npu-live-") as temp, ExitStack() as stack:
            cwd = Path(temp)
            uart = args.uart or choose_uart()
            read_uart = stack.enter_context(open_uart(uart))
            print(f"UART {uart} at 921600 8N1 · logs {logs}", flush=True)
            port = start_server(stack, args, logs / "stlink.log", cwd)
            script = cwd / "load.gdb"
            script.write_text(gdb_commands(port))
            gdb = stack.enter_context(subprocess_log(
                [args.gdb, "-nx", "--batch", args.elf.resolve(), "-x", script], logs / "gdb.log", cwd))
            capture(read_uart, gdb, logs / "uart.log", args.seconds)
    except KeyboardInterrupt:
        print(f"Logging stopped. Logs at {logs}")
        return 130
    except (OSError, RuntimeError) as exc:
        print(f"{exc}\nLogs at {logs}", file=sys.stderr)
        for name in ("gdb.log", "stlink.log"):
            path = logs / name
            if path.is_file():
                print("\n".join(path.read_text(errors="replace").splitlines()[-20:]), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
