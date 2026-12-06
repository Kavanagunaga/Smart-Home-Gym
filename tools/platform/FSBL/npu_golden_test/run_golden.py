"""RAM-load the NUCLEO golden test with ST-LINK and verify its UART result."""

import argparse
from contextlib import ExitStack, contextmanager
from datetime import datetime
import os
from pathlib import Path
import re
import shlex
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import zlib


TARGET = Path(__file__).resolve().parent
BUILD = TARGET / "build"
BUNDLES = Path(os.environ.get("STM32CUBE_BUNDLES") or Path.home() / ".local/share/stm32cube/bundles").expanduser()
INPUT_BYTES = 321_984
INPUT_ADDR = 0x34200000
RUN_COUNT = 5

BOOT = b"[GOLDEN BOOT]"
INPUT_OK = b"[GOLDEN INPUT] CRC32 verified"
PASS = b"[GOLDEN RESULT] PASS (5 runs)"
RUN = re.compile(rb"^\[GOLDEN RUN\] ([1-5]) max_abs_diff=(\d+) mean_abs_diff=\d+\.\d+ "
                 rb"repeat_max_abs_diff=(\d+) top1=(\d+):\S+ logit=\S+ expected=(\d+):\S+")


def choose_uart():
    if sys.platform.startswith("linux"):
        devices = sorted(str(path) for path in Path("/dev/serial/by-id").glob("*")
                         if "stlink" in re.sub(r"[^a-z0-9]", "", path.name.lower()) and path.exists())
    else:
        from serial.tools import list_ports

        devices = [port.device for port in list_ports.comports()
                   if "stlink" in re.sub(r"[^a-z0-9]", "", port.description.lower())]
    if len(devices) > 1:
        raise RuntimeError("multiple ST-LINK VCPs found. Select one with --uart.")
    if devices:
        return devices[0]
    if sys.platform.startswith("linux"):
        return "/dev/ttyACM0"
    raise RuntimeError("No ST-LINK VCP found. Select it with --uart.")


@contextmanager
def open_uart(path):
    if not sys.platform.startswith("linux"):
        import serial

        with serial.Serial(str(path), 921600, timeout=.1) as uart:
            uart.reset_input_buffer()
            yield lambda: uart.read(min(4096, max(1, uart.in_waiting)))
        return

    import fcntl
    import select
    import termios

    fd = os.open(path, os.O_RDONLY | os.O_NOCTTY | os.O_NONBLOCK)
    try:
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError as exc:
            raise RuntimeError(f"another golden runner is using {path}") from exc
        original = termios.tcgetattr(fd)
        raw = termios.tcgetattr(fd)
        raw[0:4] = [0, 0, termios.CLOCAL | termios.CREAD | termios.CS8, 0]
        raw[4:6] = [termios.B921600, termios.B921600]
        raw[6][termios.VMIN] = 0
        raw[6][termios.VTIME] = 0
        termios.tcsetattr(fd, termios.TCSAFLUSH, raw)
        try:
            def read():
                if not select.select([fd], [], [], .1)[0]:
                    return b""
                data = os.read(fd, 4096)
                if not data:
                    raise RuntimeError("ST-LINK UART disconnected")
                return data

            yield read
        finally:
            try:
                termios.tcsetattr(fd, termios.TCSANOW, original)
            except OSError:
                pass
    finally:
        os.close(fd)


@contextmanager
def subprocess_log(args, log, cwd):
    with log.open("wb") as output:
        proc = subprocess.Popen(args, cwd=cwd, stdin=subprocess.DEVNULL,
                                stdout=output, stderr=subprocess.STDOUT)
        try:
            yield proc
        finally:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()


def free_port():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def start_server(stack, args, log, cwd):
    if args.connect:
        return args.connect
    port = free_port()
    cmd = [str(args.server), "-p", str(port), "-l", "1",
           "-d", "-s", "-m", "1", "-g", "-cp", str(args.programmer)]
    if stdbuf := shutil.which("stdbuf"):
        cmd[:0] = [stdbuf, "-oL", "-eL"]
    if args.probe_serial:
        cmd += ["-i", args.probe_serial]
    proc = stack.enter_context(subprocess_log(cmd, log, cwd))
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            raise RuntimeError("ST-LINK server exited. Close any existing IDE debug session, "
                               "or use --connect with a server waiting for GDB.")
        if b"Waiting for debugger connection" in log.read_bytes():
            return port
        time.sleep(0.05)
    raise RuntimeError("ST-LINK server did not become ready")


def debugger_arguments(parser):
    def executable(env, bundle, version, name):
        if override := os.environ.get(env):
            return str(Path(override).expanduser().resolve())
        if os.name == "nt":
            name += ".exe"
        installed = BUNDLES / bundle / version / "bin" / name
        return str(installed) if installed.is_file() else shutil.which(name) or name

    programmer = os.environ.get("STM32_PROGRAMMER_BIN")
    if not programmer:
        local = BUNDLES / "programmer/2.23.0/bin"
        found = shutil.which("STM32_Programmer_CLI")
        programmer = local if local.is_dir() else Path(found).parent if found else Path(".")
    parser.add_argument("--uart", default=os.environ.get("STLINK_UART"), help="Override ST-LINK VCP detection")
    parser.add_argument("--gdb", default=executable("ARM_GDB", "gnu-gdb-for-stm32", "14.3.1+st.2",
                                                     "arm-none-eabi-gdb"))
    parser.add_argument("--server", default=executable("STLINK_GDBSERVER", "stlink-gdbserver", "7.14.0+st.2",
                                                       "ST-LINK_gdbserver"))
    parser.add_argument("--programmer", type=Path, default=Path(programmer).expanduser().resolve())


def gdb_commands(port):
    argv = [sys.executable, "-B", "check_readback.py"]
    compare = subprocess.list2cmdline(argv) if os.name == "nt" else shlex.join(argv)
    return f"""set pagination off
set confirm off
set remotetimeout 15
define require_stop
  if ((unsigned int)$pc & 0xfffffffe) != ((unsigned int)$arg0 & 0xfffffffe)
    printf "Unexpected stop at PC=0x%08x, CFSR/HFSR below\\n", $pc
    x/2wx 0xe000ed28
    info registers
    x/8wx $sp
    quit 2
  end
end
target remote 127.0.0.1:{port}
monitor reset
load
set $sp = *(unsigned int *)0x34180400
set $pc = Reset_Handler
hbreak *HardFault_Handler
thbreak *golden_input_breakpoint
continue
require_stop &golden_input_breakpoint
restore golden_input_s8.bin binary 0x{INPUT_ADDR:08x}
maintenance flush dcache
dump binary memory readback.bin 0x{INPUT_ADDR:08x} 0x{INPUT_ADDR + INPUT_BYTES:08x}
shell {compare}
if $_shell_exitcode != 0
  echo Golden vector readback differs\\n
  quit 3
end
echo Golden vector readback verified (321984 bytes)\\n
thbreak *golden_result_breakpoint
continue
require_stop &golden_result_breakpoint
delete breakpoints
detach
"""


def capture_uart(read_uart, log, gdb, timeout):
    deadline = time.monotonic() + timeout
    pending = b""
    crc_ok = False
    runs = []
    gdb_finished = None
    with log.open("wb") as uart_log:
        while time.monotonic() < deadline:
            if data := read_uart():
                uart_log.write(data)
                uart_log.flush()
                sys.stdout.buffer.write(data)
                sys.stdout.buffer.flush()
                *lines, pending = (pending + data).split(b"\n")
                for line in lines:
                    line = line.rstrip(b"\r")
                    if line.startswith(BOOT):
                        crc_ok = False
                        runs.clear()
                    elif line == INPUT_OK:
                        crc_ok = True
                    elif match := RUN.match(line):
                        run, max_diff, repeat_diff, top, expected = map(int, match.groups())
                        if max_diff <= 6 and repeat_diff == 0 and top == expected:
                            runs.append(run)
                    elif line.startswith(b"[GOLDEN ERROR]"):
                        raise RuntimeError("firmware reported a golden test error")
                    elif line.startswith(b"[GOLDEN RESULT]"):
                        if gdb.wait(timeout=10) != 0:
                            raise RuntimeError("GDB failed after the UART result")
                        if line != PASS or not crc_ok or runs != list(range(1, RUN_COUNT + 1)):
                            raise RuntimeError("UART did not report a verified five-run parity pass")
                        return
            status = gdb.poll()
            if status is not None:
                if status != 0:
                    raise RuntimeError(f"GDB exited with status {status}")
                if gdb_finished is None:
                    gdb_finished = time.monotonic()
                if time.monotonic() - gdb_finished > 2:
                    raise RuntimeError("GDB finished without a complete UART result")
    raise RuntimeError(f"timed out after {timeout:g} s waiting for the golden result")


def run(args, logs):
    vector = args.vector.read_bytes()
    crc = zlib.crc32(vector)
    header = args.vector.with_name("golden_expected.h").read_text()
    expected = re.search(r"GOLDEN_INPUT_CRC32 UINT32_C\(0x([0-9A-Fa-f]{8})\)", header)
    if len(vector) != INPUT_BYTES or expected is None or crc != int(expected[1], 16):
        raise RuntimeError("golden input size or CRC differs from golden_expected.h")
    with tempfile.TemporaryDirectory(prefix="npu-golden-") as temp, ExitStack() as stack:
        cwd = Path(temp)
        (cwd / "golden_input_s8.bin").write_bytes(vector)
        (cwd / "check_readback.py").write_text(
            "from pathlib import Path\n"
            "raise SystemExit(Path('golden_input_s8.bin').read_bytes() != Path('readback.bin').read_bytes())\n")
        uart = args.uart or choose_uart()
        read_uart = stack.enter_context(open_uart(uart))
        print(f"UART {uart} at 921600 8N1 · input CRC32 {crc:08X} · logs {logs}", flush=True)
        port = start_server(stack, args, logs / "stlink.log", cwd)
        script = cwd / "run.gdb"
        script.write_text(gdb_commands(port))
        gdb = stack.enter_context(subprocess_log(
            [args.gdb, "-nx", "--batch", args.elf.resolve(), "-x", script], logs / "gdb.log", cwd))
        capture_uart(read_uart, logs / "uart.log", gdb, args.timeout)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--elf", type=Path, default=BUILD / "npu_golden_test.elf")
    parser.add_argument("--vector", type=Path, required=True, help="Path to golden_input_s8.bin")
    parser.add_argument("--timeout", type=float, default=120)
    parser.add_argument("--log-dir", type=Path, default=BUILD / "runs")
    parser.add_argument("--connect", type=int, metavar="PORT", help="Reuse a local GDB server waiting for a client")
    parser.add_argument("--probe-serial", help="ST-LINK serial number when selecting among probes")
    debugger_arguments(parser)
    args = parser.parse_args()
    if not args.timeout > 0 or (args.connect is not None and not 1 <= args.connect <= 65535):
        parser.error("positive timeout and a valid GDB port required")
    if not args.elf.is_file():
        parser.error(f"{args.elf} is missing. Run make verify first.")
    args.log_dir.mkdir(parents=True, exist_ok=True)
    logs = Path(tempfile.mkdtemp(prefix=datetime.now().strftime("%Y%m%d-%H%M%S-"), dir=args.log_dir)).resolve()
    try:
        run(args, logs)
    except KeyboardInterrupt:
        print(f"Interrupted. Logs at {logs}", file=sys.stderr)
        return 130
    except (OSError, RuntimeError, subprocess.TimeoutExpired) as exc:
        print(f"{exc}\nLogs at {logs}", file=sys.stderr)
        for name in ("gdb.log", "stlink.log"):
            path = logs / name
            if path.is_file():
                print(f"--- {name} ---", file=sys.stderr)
                print("\n".join(path.read_text(errors="replace").splitlines()[-20:]), file=sys.stderr)
        return 1
    print(f"Verified five deterministic runs with ORT top-1 match and max diff <= 6 LSB. UART log {logs / 'uart.log'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
