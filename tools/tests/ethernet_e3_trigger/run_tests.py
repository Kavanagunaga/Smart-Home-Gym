#!/usr/bin/env python3
"""Run the E3 acquisition's real pretrigger/wait code against a timing model."""
import argparse
import os
from pathlib import Path
import resource
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT/'platform/FSBL/ranging_i3c_eth_e3'
E3 = ROOT/'platform/FSBL/eth_e3'
FIXTURE = Path(__file__).with_name('trigger_fixture.c.in')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--app', type=Path, default=BUILD/'generated/app.c')
    args = parser.parse_args()
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    app = args.app.read_text()
    start = app.index('        /* get pointer to the raw data buffer')
    end = app.index('        /* Keep the observed frame-ready time', start)
    trigger_path = app[start:end]
    # Capture the whole acquisition prelude. Buffer lookup is simulated too.
    events = (BUILD/'generated/event.c').read_text()
    wait = events[events.index('int platform_wait_for_event('):events.index('int platform_acknowledge_event(')]
    fixture = FIXTURE.read_text().replace('/* ACQUIRE */', trigger_path).replace('/* WAIT */', wait)
    production = [str(E3/'Src/e3_sensor.c')] if 'e3_sensor_prepare' in trigger_path else []
    if production:
        sequence = ('e3_sensor_prepare(p_dev)', 'platform_arm_frame_ready(CONF_DEVICE_ID)',
                    'vl53l9_trigger_frame(p_dev)', 'platform_wait_for_event(CONF_DEVICE_ID, PLATFORM_GPIO_IT_EVT',
                    'ready_timestamp_us[capture_index] =', 'platform_i3c_dma_rx_prepare(p_dev',
                    'vl53l9_get_frame_async(p_dev', 'transform_process_stream(p_transform',
                    'ready_timestamp_us[process_index]',
                    'platform_wait_for_event(CONF_DEVICE_ID, PLATFORM_I3C_DMA_RX_EVT',
                    'platform_i3c_dma_rx_finish(p_dev, true)', 'e3_sensor_dma_done();',
                    'vl53l9_get_frame_async_ack(p_dev', 'e3_sensor_acknowledged(p_dev',
                    'vl53l9_utils_parse_frame(p_raw_data', 'e3_sensor_frame(captured_frame_counter)')
        pos = start
        for step in sequence:
            pos = app.index(step, pos) + len(step)
    with tempfile.TemporaryDirectory(prefix='e3-trigger-') as directory:
        work = Path(directory)
        (work/'fixture.c').write_text(fixture)
        if production:
            (work/'main.h').write_text('''#include <stdint.h>
extern uint32_t SystemCoreClock;
uint32_t HAL_GetTick(void);
''')
        subprocess.run(['gcc', '-std=c11', '-g', '-O1', '-Wall', '-Wextra', '-Werror',
                        '-Wno-unused-function', '-Wno-unused-variable',
                        '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                        '-fno-pie', '-no-pie', '-I'+directory,
                        '-I'+str(E3/'Inc'), '-I'+str(ROOT/'drivers/vl53l9'),
                        '-I'+str(ROOT/'app'),
                        '-I'+str(ROOT/'interface/platform'), '-I'+str(ROOT/'interface/vl53l9'),
                        *(['-DHAVE_GATE'] if production else []), str(work/'fixture.c'),
                        *production, '-o', str(work/'test')], check=True)
        cases = ('early_second_trigger', 'post_ack_guard', 'wait_already_signaled',
                 'delayed_interrupt', 'missed_interrupt', 'timeout_no_frame',
                 'ack_not_released', 'ack_delayed_release', 'ack_command_error', 'ack_bus_error',
                 'ready_stuck_high', 'prior_blanking_fault',
                 'wraparound', 'network_fault', 'stuck_cycle_counter') if production else ('early_second_trigger',)
        for case in cases:
            result = subprocess.run([str(work/'test'), case], capture_output=True, text=True,
                                    env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'), timeout=5)
            print(('PASS ' if result.returncode == 0 else 'FAIL ')+case)
            if result.returncode:
                print(result.stdout+result.stderr)
                return 1
        print(f'{len(cases)}/{len(cases)} passed')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
