"""Generate E3-only copies with narrowly anchored changes to pinned baseline sources."""
import argparse
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[3]
E2 = ROOT / 'platform/FSBL/eth_e2'
TRANSFORM = ROOT / 'lib/transform/vl53l9-transform-c/vl53l9-transform-c-lib/src/vl53l9_transform.c'
DRIVER = ROOT / 'drivers/vl53l9/vl53l9.c'


def replace(text, old, new, count=1):
    if text.count(old) != count:
        raise ValueError(f'baseline anchor changed for {old!r}')
    return text.replace(old, new)


def main_source():
    source = (E2 / 'Core/Src/main.c').read_text()
    return replace(replace(source, '"eth_e2.h"', '"eth_e3.h"'), 'eth_e2_run(', 'eth_e3_run(')


def app_source():
    app = (E2 / 'Src/vl53l9_app_e2.c').read_text()
    app = replace(app, '#include "eth_e2.h"', '#include "eth_e1.h"\n#include "eth_e3.h"\n#include "e3_sensor.h"\n#include "depth_protocol.h"')
    app = replace(app, 'void vl53l9_e2_capture(void)', '''static void stop_if_network_failed(void *dev) {
    if (!eth_e3_failed()) return;
    /* Called at acquisition boundaries with no raw buffer owned by I3C DMA. */
    int stop_rc = vl53l9_stop(dev);
    vl53l9_status_t status = {0};
    int status_rc = vl53l9_get_status(dev, &status);
    printf("[E3 SENSOR STOP] stop_rc=%d status_rc=%d fsm=%u command=%u\\n",
           stop_rc, status_rc, status.fsm, status.command);
    eth_e1_assert("stream fault at acquisition boundary");
}

void vl53l9_e3_stream(void)''')
    app = replace(app, 'E2 requires the unchanged', 'E3 requires the unchanged')
    app = replace(app, '    vl53l9_utils_set_profile(p_dev, p_profile);', '''    ret = vl53l9_utils_set_profile(p_dev, p_profile);
    if (ret) {
        printf("[E3 SENSOR ERROR] profile setup rc=%d\\n", ret);
        vl53l9_app_handle_error();
    }''')
    app = replace(app, '    ret = vl53l9_start(p_dev);', '''    ret = e3_sensor_configure(p_dev, p_profile->frame_period_us, p_profile->context,
                              p_profile->power, p_profile->exposure_ms);
    if (ret) {
        printf("[E3 SENSOR ERROR] profile readback rc=%d\\n", ret);
        vl53l9_app_handle_error();
    }
    eth_e3_network_init();
    ret = vl53l9_start(p_dev);''')
    app = replace(app, '''    uint32_t start_time = platform_profiler_get_timestamp();
    uint32_t stop_time;
    float frame_rate;
''', '')
    app = replace(app, '            ret = transform_process_stream(p_transform, &stream_buffers);', '''            uint32_t transform_start = DWT->CYCCNT;
            ret = transform_process_stream(p_transform, &stream_buffers);
            eth_e3_transform_time(DWT->CYCCNT - transform_start);''')
    app = replace(app, '        platform_stream_diag_begin(CONF_DEVICE_ID, captured_frame_counter, last_processed_frame_counter);',
                  '''        stop_if_network_failed(p_dev);
        ret = e3_sensor_prepare(p_dev);
        stop_if_network_failed(p_dev);
        if (ret) {
            printf("[E3 SENSOR ERROR] pre-trigger gate rc=%d\\n", ret);
            vl53l9_app_handle_error();
        }
        platform_stream_diag_begin(CONF_DEVICE_ID, captured_frame_counter, last_processed_frame_counter);''')
    app = replace(app, '        platform_stream_diag_wait_return(ret);', '''        platform_stream_diag_wait_return(ret);
        e3_sensor_wait_result(p_dev, ret);''')
    app = replace(app, '        ret = vl53l9_get_frame_async_ack(p_dev, p_raw_data, raw_buffer_size);', '''        e3_sensor_dma_done();
        ret = vl53l9_get_frame_async_ack(p_dev, p_raw_data, raw_buffer_size);
        ret = e3_sensor_acknowledged(p_dev, ret);''')
    start = app.index('            if (!depth_snapshot_capture')
    stop = app.index('\n        }\n', start)
    app = app[:start] + '''            eth_e3_offer(values, last_processed_frame_counter, ready_timestamp_us[process_index]);''' + app[stop:]
    start = app.index('        /* First snapshot is complete.')
    stop = app.index('        /* swap capture and process buffers */', start)
    app = app[:start] + '''        e3_sensor_frame(captured_frame_counter);
        eth_e3_capture_counter(captured_frame_counter);
        eth_e3_service();
        stop_if_network_failed(p_dev);

''' + app[stop:]
    return re.sub(r'^( +)vl53l9_app_handle_error\(\);',
                  r'\1eth_e3_sensor_error();\n\1e3_sensor_dump();\n\g<0>', app, flags=re.M)


def event_source():
    source = (ROOT / 'interface/platform/platform_utils.c').read_text()
    source = replace(source, 'while (g_pd9_irq_diag.count == g_pd9_frame.generation && !_timeout_expire(to_start, timeout_ms)) {\n            }',
                     'while (g_pd9_irq_diag.count == g_pd9_frame.generation && !_timeout_expire(to_start, timeout_ms)) {\n                eth_e3_service();\n            }')
    source = replace(source, 'while (!(*p_event_flag) && !_timeout_expire(to_start, timeout_ms))\n        ;',
                     'while (!(*p_event_flag) && !_timeout_expire(to_start, timeout_ms)) {\n        if (event == PLATFORM_I3C_DMA_RX_EVT) eth_e3_service();\n    }')
    source = replace(source, '    uint32_t count, tick_ms, pin, attempt;',
                     '    uint32_t count, tick_ms, pin, attempt, cycles;')
    source = replace(source, '        g_pd9_irq_diag.tick_ms = HAL_GetTick();',
                     '        g_pd9_irq_diag.tick_ms = HAL_GetTick();\n        g_pd9_irq_diag.cycles = DWT->CYCCNT;')
    return '#include "eth_e3.h"\n#include "e3_sensor.h"\n' + source + '''
void e3_sensor_sample_pd9(e3_pd9_sample_t *sample) {
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    *sample = (e3_pd9_sample_t){
        .cycles = DWT->CYCCNT,
        .tick_ms = HAL_GetTick(),
        .generation = g_pd9_irq_diag.count,
        .irq_cycles = g_pd9_irq_diag.cycles,
        .pin = (GPIOD->IDR & GPIO_PIN_9) != 0U,
        .pending = __HAL_GPIO_EXTI_GET_FALLING_IT(GPIO_PIN_9) != 0U,
    };
    __set_PRIMASK(primask);
}
'''


def driver_source():
    source = DRIVER.read_text()
    source = replace(source, '    ret = vl53l9_write8(p_dev, VL53L9_REGADDR_COMMAND, (uint8_t)cmd);\n    CHECK_RET(ret);',
                     '''    bool trace = cmd == COMMAND_TRIGGER_NEXT_FRAME || cmd == COMMAND_ACK_FRAME_READ;
    bool ack = cmd == COMMAND_ACK_FRAME_READ;
    if (trace) e3_sensor_command(ack, E3_CMD_WRITE_BEGIN);
    ret = vl53l9_write8(p_dev, VL53L9_REGADDR_COMMAND, (uint8_t)cmd);
    if (trace) e3_sensor_command(ack, E3_CMD_WRITE_END);
    CHECK_RET(ret);''')
    source = replace(source, '        if (current_cmd == COMMAND_NONE) { // avoid delay if not nessesary',
                     '''        if (current_cmd == COMMAND_NONE) { // avoid delay if not nessesary
            if (trace) e3_sensor_command(ack, E3_CMD_CLEARED);''')
    return '#include "e3_sensor.h"\n' + source


def transform_source():
    source = TRANSFORM.read_text()
    source, count = re.subn(r'^    ret = _process_\w+\(.*\);$', r'    eth_e3_service();\n\g<0>', source, flags=re.M)
    if count != 13:
        raise ValueError(f'transform pass anchors changed: {count}')
    return '#include "eth_e3.h"\n' + source


def adapter_source():
    return (E2 / 'Src/ethernetif_e2.c').read_text() + '''
#include "eth_e3.h"

void eth_e3_dma_counters(uint32_t out[3]) {
    out[0] = tx_backpressure;
    out[1] = rx_no_slot;
    out[2] = error_irqs;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('kind', choices=('main', 'app', 'event', 'transform', 'adapter', 'driver'))
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(globals()[f'{args.kind}_source']())


if __name__ == '__main__':
    main()
