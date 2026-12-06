#!/usr/bin/env python3
"""Run the D1 controller against a fake bus and the actual volatile register helper."""

from pathlib import Path
import os
import re
import subprocess
import tempfile

here = Path(__file__).resolve().parent
root = here.parents[1]
d1 = root / "platform/FSBL/dual_d1"
driver = root / "drivers/vl53l9"
health_operations = (
    "after_xshut", "after_volatile", "after_daa_sdr", "before_init",
    "after_init", "after_calibration", "after_dma", "standby",
)
health_cases = {
    "health_xshut": (1, True, True),
    "health_volatile": (2, True, True),
    "health_daa": (3, False, True),
    "health_before_init": (4, True, True),
    "health_init": (5, True, True),
    "health_calibration": (6, True, False),
    "health_dma": (7, True, True),
    "health_standby": (8, True, True),
    "health_status_read_failed": (1, False, True),
    "health_code_read_failed": (5, True, False),
}
tests = (
    "a_only", "b_only", "dual", "occupied_default", "move_failed", "daa_missing",
    "daa_duplicate", "daa_unexpected", "daa_bus_error", "daa_address_error",
    "init_b_failed", "irq_isolation", "dma_start_error", "dma_wait_timeout",
    "dma_finish_error", "dma_data_error", "xshut_failed", "model_mismatch",
    "config_read_failed", "fsm_mismatch", "program_failed", "default_still_present",
    "initial_wrong_deviceid", "initial_wrong_instance", "post_wrong_deviceid", "post_wrong_instance",
    *health_cases,
    "identity_first_a_only", "identity_first_health_status_read_failed", "identity_first_health_code_nonzero",
    "identity_first_model_mismatch", "identity_first_occupied_default", "identity_first_b_only",
    "no_preprobes_a_only", "no_preprobes_model_mismatch", "no_preprobes_fsm_mismatch",
    "no_preprobes_health_status_read_failed", "no_preprobes_health_code_nonzero",
    "no_preprobes_default_still_present", "no_preprobes_b_only",
)

trace_operations = (
    "xshut_release", "initial_get_device_id", "initial_get_com_config", "initial_read_system_fsm",
    "set_com_config", "post_get_device_id", "post_get_com_config", "default_address_absence",
)
trace_cases = {
    "a_only": (8, "absent=1", "hal_error=0x00000100"),
    "xshut_failed": (1, "rc=-3", "hal_error=0x00000100"),
    "model_mismatch": (3, "rc=0", "deviceid=0x00"),
    "config_read_failed": (3, "rc=-4", "hal_error=0x00000100"),
    "fsm_mismatch": (4, "rc=0", "fsm=2 expected_fsm=1"),
    "program_failed": (5, "rc=-4", "requested_addr=0x2a requested_instance=1"),
    "move_failed": (6, "rc=-3", "addr=0x2a"),
    "default_still_present": (8, "rc=-3", "hal_error=0x00000000"),
    "initial_wrong_deviceid": (3, "addr=0x29", "deviceid=0x29 instance=0 expected_deviceid=0x00"),
    "initial_wrong_instance": (3, "addr=0x29", "deviceid=0x00 instance=1 expected_deviceid=0x00 expected_instance=0"),
    "post_wrong_deviceid": (7, "addr=0x2a", "deviceid=0x00 instance=1 expected_deviceid=0x2a"),
    "post_wrong_instance": (7, "addr=0x2a", "deviceid=0x2a instance=0 expected_deviceid=0x2a expected_instance=1"),
}

with tempfile.TemporaryDirectory(prefix="vl53l9-d1-tests-") as work:
    # Compile the shipped register helper with this fixture's instrumented transport.
    # The shipped init/calibration code contains MCU dependencies. The fixture
    # provides those two boundaries and keeps the real address/register writes.
    source = (driver / "vl53l9.c").read_text()
    begin = source.index("int vl53l9_set_com_config(")
    end = source.index("int vl53l9_get_calib_data(")
    volatile_driver = Path(work) / "volatile_driver.c"
    volatile_driver.write_text(
        '#include "vl53l9.h"\n#include "vl53l9_platform.h"\n#include "vl53l9_reg.h"\n'
        "#define CHECK_NULL_PTR(p) do { if (!(p)) return VL53L9_ERROR_INVALID_PARAM; } while (0)\n"
        "#define CHECK_RET(r) do { if (r) return (r); } while (0)\n" + source[begin:end]
    )
    binary = Path(work) / "d1"
    subprocess.run(
        [os.environ.get("CC", "gcc"), "-std=c11", "-g", "-O1", "-Wall", "-Wextra", "-Werror",
         "-fno-omit-frame-pointer", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-no-pie",
         "-DD1_DUAL_I3C",
         *(f"-I{p}" for p in (here, d1 / "Inc", root / "app", driver, root / "interface/vl53l9")),
         d1 / "Src/d1_control.c", here / "test_d1.c", volatile_driver, "-o", binary],
        check=True,
    )
    environment = {**os.environ, "ASAN_OPTIONS": "detect_leaks=0:halt_on_error=1"}
    for name in tests:
        result = subprocess.run([binary, name], env=environment, capture_output=True, text=True, timeout=5)
        if result.returncode:
            raise SystemExit(f"FAIL {name}\n{result.stdout}{result.stderr}")
        if name in trace_cases:
            lines = [line for line in result.stdout.splitlines() if line.startswith("[D1 LEGACY TRACE]")]
            count, *fields = trace_cases[name]
            assert len(lines) == count, result.stdout
            for op, line in zip(trace_operations, lines):
                assert f"id=A op={op} " in line and "state=0x10" in line, line
            assert all(field in lines[-1] for field in fields), lines[-1]
            if name != "a_only":
                assert "[D1 FAIL] phase=legacy id=0 " in result.stdout
                assert result.stdout.index("[D1 FAIL]") < result.stdout.index(lines[0])
            else:
                assert "addr=0x29" in lines[2] and "deviceid=0x00 instance=0 expected_deviceid=0x00" in lines[2]
                assert "addr=0x2a" in lines[6] and "deviceid=0x2a instance=1 expected_deviceid=0x2a" in lines[6]
            if name == "model_mismatch":
                assert "model=0x53334c38 expected_model=0x53334c39" in lines[1], lines[1]
            if name == "config_read_failed":
                assert "deviceid=" not in lines[-1] and "instance=" not in lines[-1], lines[-1]
            if name == "move_failed":
                assert "model=" not in lines[-1], lines[-1]
            if name == "default_still_present":
                assert "absent=1" not in lines[-1], lines[-1]
        if name in health_cases or name == "a_only":
            rows = [line for line in result.stdout.splitlines() if line.startswith("[D1 HEALTH]")]
            count, status, code = health_cases.get(name, (8, False, False))
            assert len(rows) == count, result.stdout
            times = []
            for op, row in zip(health_operations, rows):
                assert f"id=A op={op} " in row and "status_state=0x10" in row and "code_state=0x10" in row, row
                window = re.search(r" t_ms=(\d+)\.\.(\d+) ", row)
                assert window, row
                times.extend(map(int, window.groups()))
            assert times == sorted(times), rows
            summary = next(line for line in result.stdout.splitlines() if line.startswith("[D1 HEALTH FIRST]"))
            op = health_operations[count - 1]
            assert f"status_op={op if status else 'none'}" in summary, summary
            assert f"code_op={op if code else 'none'}" in summary, summary
            if name == "health_status_read_failed":
                assert "status_rc=-4" in rows[-1] and "status_hal=0x00000100" in rows[-1], rows[-1]
                assert "sensor_error=" not in rows[-1] and "fw_error=0x0005" in rows[-1], rows[-1]
            if name == "health_code_read_failed":
                assert "code_rc=-4" in rows[-1] and "code_hal=0x00000100" in rows[-1], rows[-1]
                assert "sensor_error=0x80" in rows[-1] and "fw_error=" not in rows[-1], rows[-1]
            if name != "a_only":
                assert result.stdout.index("[D1 FAIL]") < result.stdout.index(rows[0])
                assert "[D1 PASS]" not in result.stdout
        if name == "a_only":
            assert "[D1 ORDER] id=A order=health_first" in result.stdout
        identity_case = name.removeprefix("identity_first_").removeprefix("no_preprobes_")
        if identity_case != name:
            if identity_case == "b_only":
                assert "[D1 FAIL] phase=mode" in result.stdout
            else:
                assert "[D1 ORDER] id=A order=identity_first" in result.stdout
            skipped = "[D1 ISOLATION] id=A pre_release_probes=skipped" in result.stdout
            assert skipped == (name.startswith("no_preprobes_") and identity_case != "b_only"), result.stdout
            if identity_case == "a_only":
                assert result.stdout.count("[D1 HEALTH] id=A") == 8
                assert "[D1 PASS] mask=0x1" in result.stdout
            else:
                assert "[D1 PASS]" not in result.stdout
            if identity_case in ("health_code_nonzero", "health_status_read_failed"):
                row = next(line for line in result.stdout.splitlines() if line.startswith("[D1 HEALTH] id=A"))
                assert "fw_error=0x0005" in row and "code_rc=0" in row, row
                expected_status = "status_rc=0" if identity_case == "health_code_nonzero" else "status_rc=-4"
                assert expected_status in row, row
                assert "[D1 FAIL] phase=legacy id=0" in result.stdout
        print(f"PASS {name}")

    dual_cases = {
        "a_only": ("[D1 PASS] mask=0x1", ("A",)),
        "b_only": ("[D1 PASS] mask=0x2", ("B",)),
        "dual": ("[D1 PASS] mask=0x3", ("A", "B")),
        "i3c2_occupied_default": ("phase=bus_not_isolated id=1", ()),
        "i3c2_wrong_pid": ("phase=entdaa id=1", ()),
        "i3c2_daa_bus_error": ("phase=entdaa id=1", ()),
        "i3c2_health_fault": ("phase=legacy id=1", ()),
        "i3c2_dma_timeout": ("phase=dma_model_read id=1", ()),
    }
    for name, (expected, sensors) in dual_cases.items():
        result = subprocess.run([binary, name, "--dual-i3c"], env=environment, capture_output=True, text=True, timeout=5)
        assert result.returncode == 0 and expected in result.stdout, result.stdout + result.stderr
        for id, bus in (("A", "I3C1"), ("B", "I3C2")):
            if sensors:
                summary = f"[D1 CONTROLLER] id={id} bus={bus} state=0x10 error=0x0"
                assert (summary in result.stdout) == (id in sensors), result.stdout
        if not sensors:
            failure = next(line for line in result.stdout.splitlines() if line.startswith("[D1 FAIL]"))
            assert "bus=I3C2" in failure and "[D1 PASS]" not in result.stdout, result.stdout
            if name == "i3c2_daa_bus_error":
                assert " i3c=0x200 " in failure, failure
            if name == "i3c2_health_fault":
                assert any("id=B" in line and "fw_error=0x0005 bus=I3C2" in line
                           for line in result.stdout.splitlines()), result.stdout
        print(f"PASS dual_i3c_{name}")

    transport = Path(work) / "transport.c"
    subprocess.run(["python3", d1 / "overlay.py", "transport", transport], check=True)
    subprocess.run(
        [os.environ.get("CC", "gcc"), "-std=c11", "-g", "-O1", "-Wall", "-Wextra", "-Werror",
         "-fno-omit-frame-pointer", "-fsanitize=address,undefined",
         "-fno-sanitize-recover=all", "-no-pie",
         *(f"-I{p}" for p in (here.parent / "i3c_async_lifetime", root / "app", driver)),
         transport, here / "test_shared_owner.c", "-o", binary],
        check=True,
    )
    subprocess.run([binary], env=environment, timeout=5, check=True)
    print("PASS shared_controller_owner")

    # Exercise the actual D1 wrappers with a simulated polling HAL and registers.
    subprocess.run(
        [os.environ.get("CC", "gcc"), "-std=c11", "-g", "-O1", "-Wall", "-Wextra", "-Werror",
         "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-no-pie",
         "-DD1_DUAL_I3C", f"-I{here / 'bus_trace'}", f"-I{d1 / 'Inc'}",
         d1 / "Src/d1_bus_trace.c", here / "test_bus_trace.c", "-o", binary],
        check=True,
    )
    bus_cases = {
        "tx_first": ("op=index_tx addr=0x29 dir=W len=2 hal_rc=1 reg=0x0066",
                     "hal_error=0x00100100 ser=0x00000100"),
        "rx_first": ("op=data_rx addr=0x29 dir=R len=1 hal_rc=1 reg=0x0066",
                     "hal_error=0x00000100 ser=0x00000100"),
        "failed_desc": ("op=add_desc addr=0x29 dir=W len=2 hal_rc=2 reg=0x0066", None),
        "unexpected_ack": ("op=address_probe addr=0x2b dir=W len=0 hal_rc=0",
                           "hal_error=0x00000000 ser=0x00000000"),
        "other_modes": (None, None),
    }
    for name, (operation, error) in bus_cases.items():
        result = subprocess.run([binary, name], env=environment, capture_output=True,
                                text=True, timeout=5, check=True)
        assert result.stdout.count("[D1 BUS EXPECTED_NACK]") == 2, result.stdout
        failure = result.stdout.split("[D1 BUS FIRST] ")
        if operation is None:
            assert len(failure) == 1, result.stdout
        else:
            assert len(failure) == 2 and failure[1].startswith(operation), result.stdout
            assert "cfgr=0x00000077 timing0=0x00000011 timing1=0x00000033" in failure[1], result.stdout
            assert "reg=0x0064" not in failure[1], result.stdout
            assert ("ctrl=0x12345678" in failure[1]) == (name != "failed_desc"), result.stdout
            ticks = re.findall(r"\[D1 BUS (?:PRE|POST)\] t_ms=(\d+)", failure[1])
            assert ticks == {"rx_first": ["3", "4"], "failed_desc": ["2", "2"]}.get(name, ["2", "3"]), result.stdout
            if error:
                assert error in failure[1].split("[D1 BUS POST]")[1], result.stdout
        print(f"PASS bus_trace_{name}")

    result = subprocess.run([binary, "independent_controllers"], env=environment,
                            capture_output=True, text=True, timeout=5, check=True)
    failures = [line for line in result.stdout.splitlines() if line.startswith("[D1 BUS FIRST]")]
    assert len(failures) == 2, result.stdout
    assert "reg=0x0066" in failures[0] and failures[0].endswith("bus=I3C1"), result.stdout
    assert "reg=0x008c" in failures[1] and failures[1].endswith("bus=I3C2"), result.stdout
    assert "timing0=0x00000022" in result.stdout.split(failures[1])[1], result.stdout
    print("PASS bus_trace_independent_controllers")

    total = len(tests) + len(dual_cases) + 2 + len(bus_cases)
    print(f"{total}/{total} passed")
