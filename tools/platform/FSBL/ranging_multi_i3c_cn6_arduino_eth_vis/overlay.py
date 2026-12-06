"""Create build-local overlays from the verified standalone dual and E3 sources."""
import argparse
import importlib.util
from pathlib import Path

FSBL = Path(__file__).resolve().parent.parent
DUAL = FSBL / 'ranging_multi_i3c_cn6_arduino'
E3 = FSBL / 'eth_e3'


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


dual = load('factory_dual_overlay', DUAL / 'overlay.py')
e3 = load('e3_overlay', E3 / 'overlay.py')
replace = dual.replace
INCLUDE = '#include "eth_dual.h"\n'


def main_source(i3c2_route="cn6"):
    source = '#include "i3c1_long_wire.h"\n' + dual.main_source(i3c2_route)
    source = replace(source, "  if (HAL_I3C_Init(&hi3c1) != HAL_OK)",
                     "  i3c1_long_wire_timing(&hi3c1, I3C1_LONG_WIRE_LEGACY);\n"
                     "  if (HAL_I3C_Init(&hi3c1) != HAL_OK)")
    source = replace(source, "  dual_start_camera_clock();",
                     '  dual_start_camera_clock();\n  i3c1_long_wire_report(&hi3c1, "legacy");')
    source = replace(source, '  /* Enable I-cache and D-cache */',
                     '  const bool eth_memory_ok = eth_e1_memory_configure();\n'
                     '  /* Enable I-cache and D-cache */')
    source = replace(source, '  /* Infinite loop */',
                     '  eth_e1_memory_log();\n'
                     '  if (!eth_memory_ok || (SCB->CCR & SCB_CCR_DC_Msk) == 0U)\n'
                     '    eth_e1_assert("Ethernet MPU/cache configuration");\n\n'
                     '  /* Infinite loop */')
    return '#include "eth_e1.h"\n' + source


def app_source(i3c2_route="cn6"):
    source = dual.app_source(i3c2_route)
    source = replace(source, '    dual_begin_stream();',
                     '''    dual_require(DUAL_BOARD, "ethernet_depth_geometry",
                 out_width == DEPTH_WIDTH && out_height == DEPTH_HEIGHT &&
                 frame_buffer_size == DEPTH_FRAME_BYTES ? 0 : VL53L9_ERROR_INVALID_PARAM);
    eth_dual_network_init();
    dual_begin_stream();
    eth_dual_service();''')
    source = replace(source, '            dual_require(prev_sensor, "process_depth",',
                     '            uint32_t transform_start = platform_profiler_get_timestamp();\n'
                     '            dual_require(prev_sensor, "process_depth",')
    source = replace(source, '            dual_record_processed(prev_sensor,',
                     '            eth_dual_transform_profile(platform_profiler_get_timestamp() - transform_start);\n'
                     '            dual_record_processed(prev_sensor,')
    source = replace(source, '''        dual_require(current_sensor, "ack_sensor_frame",
                     vl53l9_get_frame_async_ack(p_dev_current, p_raw_data_current, raw_buffer_size));''',
                     '''        dual_require(current_sensor, "ack_sensor_frame",
                     eth_dual_ack_frame(current_sensor, p_dev_current, p_raw_data_current, raw_buffer_size));''')
    source = replace(source, '        dual_report_frames();',
                     '        dual_report_frames();\n        eth_dual_service();')
    return INCLUDE + source


def event_source(i3c2_route="cn6", cn2_sdr_12_5mhz=False, cn2_i3c1_sdr_5mhz=False, cn2_dual_sdr_5mhz=False):
    source = '#include "i3c1_long_wire.h"\n' + dual.event_source(i3c2_route)
    daa_stage = "daa_timing_1MHz" if i3c2_route == "cn6" else "daa_timing"
    sdr_stage = "i3c_timing_12_5MHz" if i3c2_route == "cn6" else "i3c_sdr_timing"
    sdr_stages = f'bus == &hi3c1 ? "i3c_sdr_2_5MHz" : "{sdr_stage}"'
    if cn2_sdr_12_5mhz:
        sdr_stages = '"i3c_sdr_12_5MHz"'
    elif cn2_dual_sdr_5mhz:
        sdr_stages = '"i3c_sdr_5MHz"'
    elif cn2_i3c1_sdr_5mhz:
        sdr_stages = 'bus == &hi3c1 ? "i3c_sdr_5MHz" : "i3c_sdr_8_33MHz"'
    source = replace(source, f'        dual_require(id, "{daa_stage}",',
                     f'        dual_require(id, bus == &hi3c1 ? "daa_timing_long_wire" : "{daa_stage}",')
    source = replace(source, f'        dual_require(id, "{sdr_stage}",',
                     f'        dual_require(id, {sdr_stages},')
    source = replace(source, '    HAL_StatusTypeDef init_rc = HAL_I3C_Init(p_hi3c);',
                     '''    if (p_hi3c == &hi3c1) {
        i3c1_long_wire_timing(p_hi3c, freq == I3C_SCL_FREQ_1MHZ ? I3C1_LONG_WIRE_DAA : I3C1_LONG_WIRE_SDR);
    }
    HAL_StatusTypeDef init_rc = HAL_I3C_Init(p_hi3c);
    if (init_rc == HAL_OK && p_hi3c == &hi3c1) {
        i3c1_long_wire_report(p_hi3c, freq == I3C_SCL_FREQ_1MHZ ? "daa" : "sdr");
    }''')
    if cn2_sdr_12_5mhz:
        # Leave the stock I3C_SCL_FREQ_12_5MHZ fields intact on both buses.
        # Apply the established per-bus overrides only for DAA.
        source = replace(source, '''    if (p_hi3c == &hi3c2) {
        dual_cn2_set_timing(p_hi3c, freq == I3C_SCL_FREQ_12_5MHZ);
    }
    if (p_hi3c == &hi3c1) {
        i3c1_long_wire_timing(p_hi3c, freq == I3C_SCL_FREQ_1MHZ ? I3C1_LONG_WIRE_DAA : I3C1_LONG_WIRE_SDR);
    }''', '''    if (freq == I3C_SCL_FREQ_1MHZ) {
        if (p_hi3c == &hi3c2) {
            dual_cn2_set_timing(p_hi3c, false);
        } else if (p_hi3c == &hi3c1) {
            i3c1_long_wire_timing(p_hi3c, I3C1_LONG_WIRE_DAA);
        }
    }''')
    elif cn2_i3c1_sdr_5mhz or cn2_dual_sdr_5mhz:
        source = replace(source, ': I3C1_LONG_WIRE_SDR);', ': I3C1_LONG_WIRE_SDR_5MHZ);')
    if cn2_sdr_12_5mhz or cn2_i3c1_sdr_5mhz or cn2_dual_sdr_5mhz:
        source = replace(source, '    if (init_rc != HAL_OK) {',
                         r'''    if (init_rc == HAL_OK && p_hi3c == &hi3c2 && freq == I3C_SCL_FREQ_12_5MHZ) {
        printf("[I3C2 TIMING] sensor=B route=CN2 phase=sdr kernel_hz=%lu"
               " TIMINGR0=0x%08lX TIMINGR1=0x%08lX\n",
               (unsigned long)HAL_RCCEx_GetPeriphCLKFreq(RCC_PERIPHCLK_I3C2),
               (unsigned long)p_hi3c->Instance->TIMINGR0, (unsigned long)p_hi3c->Instance->TIMINGR1);
    }
    if (init_rc != HAL_OK) {''')
    source = replace(source, '    HAL_Delay(delay_ms);', '    eth_dual_delay(delay_ms);')
    source = replace(source, '    while (!(*p_event_flag) && !_timeout_expire(to_start, timeout_ms))\n        ;',
                     '''    while (!(*p_event_flag) && !_timeout_expire(to_start, timeout_ms)) {
        if (event == PLATFORM_I3C_DMA_RX_EVT) eth_dual_service();
    }''')
    return INCLUDE + source


def platform_source():
    source = (dual.ROOT / 'interface/vl53l9/vl53l9_platform.c').read_text()
    source = replace(source, '    HAL_Delay(delay_ms);', '    eth_dual_delay(delay_ms);')
    for transfer in ('read', 'write'):
        signature = ('(void *const p_dev, I3C_PrivateTypeDef *aPrivateDescriptor, '
                     'I3C_XferTypeDef *aContextBuffers) {')
        source = replace(source, f'static int _i3c_{transfer}{signature}',
                         f'static int _i3c_{transfer}_once{signature}')
    return INCLUDE + source + '\n#include "eth_dual_ack.inc"\n'


def ranging_source():
    source = (DUAL / 'dual_ranging.c').read_text()
    source = replace(source, '    volatile uint32_t generation;',
                     '''    volatile uint32_t generation;
    volatile uint32_t first_irq_ms;
    volatile uint32_t baseline;
    uint32_t previous_irq_ms;
    uint64_t capture_stamp_us;''')
    source = replace(source, '    uint32_t baseline;\n', '')
    source = replace(source, '    for (;;) __WFI();', '    eth_dual_contain();\n    for (;;) __WFI();')
    source = replace(source, '''    if (pin == INTR_CAM_Pin) ++sensors[DUAL_CAMERA].generation;
    if (pin == INTR_ARD_Pin) ++sensors[DUAL_ARDUINO].generation;''',
                     '''    if (pin != INTR_CAM_Pin && pin != INTR_ARD_Pin) return;
    sensor_state_t *s = &sensors[pin == INTR_CAM_Pin ? DUAL_CAMERA : DUAL_ARDUINO];
    if (s->generation == s->baseline) s->first_irq_ms = HAL_GetTick();
    ++s->generation;''')
    source = replace(source, '                dual_require(id, "trigger_deadline", VL53L9_ERROR_TIMEOUT);\n            }',
                     '                dual_require(id, "trigger_deadline", VL53L9_ERROR_TIMEOUT);\n'
                     '            }\n            eth_dual_service();')
    source = replace(source, '    const sensor_state_t *s = &sensors[id];',
                     '    sensor_state_t *s = &sensors[id];')
    source = replace(source, '''           (uint32_t)(HAL_GetTick() - started) < FRAME_READY_TIMEOUT_MS) {
    }
    int rc = s->generation == s->baseline ? VL53L9_ERROR_TIMEOUT : 0;''',
                     '''           (uint32_t)(HAL_GetTick() - started) < FRAME_READY_TIMEOUT_MS) {
        eth_dual_service();
    }
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    bool seen = s->generation != s->baseline;
    uint32_t irq_ms = s->first_irq_ms;
    __set_PRIMASK(primask);
    int rc = seen ? 0 : VL53L9_ERROR_TIMEOUT;''')
    source = replace(source, '    dual_require(id, "frame_ready_irq", rc);',
                     '''    dual_require(id, "frame_ready_irq", rc);
    s->capture_stamp_us += (uint64_t)(uint32_t)(irq_ms - s->previous_irq_ms) * 1000U;
    s->previous_irq_ms = irq_ms;''')
    source = replace(source, '        HAL_Delay(1);', '        eth_dual_delay(1);')
    source = replace(source, '    s->captured = true;',
                     '    eth_dual_capture(id, s->captured ? delta - 1U : 0U);\n    s->captured = true;')
    source = replace(source, '    ++s->processed_count;',
                     '    ++s->processed_count;\n'
                     '    eth_dual_offer(id, depth, s->processed_frame, s->capture_stamp_us);')
    return INCLUDE + source


def wire_source():
    # Reuse E3 layout and CRC implementation. Identity must be inserted before the CRC pass.
    source = (E3 / 'Src/e3_wire.c').read_text()
    source = replace(source, 'size_t e3_fragment(const e3_frame_t *frame, uint32_t session, uint32_t seq,',
                     'size_t dual_fragment(const e3_frame_t *frame, unsigned sensor, uint32_t session, uint32_t seq,')
    source = replace(source, 'if (index >= DEPTH_FRAGMENTS || !seq || !session)',
                     'if (sensor >= 2 || index >= DEPTH_FRAGMENTS || !seq || !session)')
    source = replace(source, '    out[5] = 1;', '    out[5] = 1;\n    put16(out + 10, sensor);')
    source = replace(source, 'void e3_status(uint8_t out[E3_STATUS_BYTES], uint32_t session, bool final,',
                     'void dual_status(uint8_t out[DUAL_STATUS_BYTES], unsigned sensor, uint32_t session, bool final,')
    return (INCLUDE + source.replace('out[4] = 2;', 'out[4] = 3;')
            .replace('E3_STATUS_BYTES', 'DUAL_STATUS_BYTES')
            .replace('    put32(out + DUAL_STATUS_BYTES - 4,',
                     '    put32(out + DUAL_STATUS_BYTES - 8, sensor);\n'
                     '    put32(out + DUAL_STATUS_BYTES - 4,'))


def transform_source():
    return e3.transform_source().replace('"eth_e3.h"', '"eth_dual.h"').replace(
        'eth_e3_service();', 'eth_dual_service();')


SOURCES = {
    'main': main_source, 'msp': dual.msp_source, 'event': event_source, 'app': app_source,
    'ranging': ranging_source, 'platform': platform_source, 'wire': wire_source,
    'transform': transform_source, 'adapter': e3.adapter_source,
}
ROUTED_SOURCES = {'main', 'msp', 'app', 'event', 'hal_i3c'}
SOURCES['hal_i3c'] = dual.hal_source

if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('kind', choices=SOURCES)
    parser.add_argument('output', type=Path)
    parser.add_argument('--i3c2-route', choices=('cn6', 'cn2'), default='cn6')
    bench = parser.add_mutually_exclusive_group()
    bench.add_argument('--cn2-sdr-12-5mhz', action='store_true')
    bench.add_argument('--cn2-i3c1-sdr-5mhz', action='store_true')
    bench.add_argument('--cn2-dual-sdr-5mhz', action='store_true')
    args = parser.parse_args()
    if (args.cn2_sdr_12_5mhz or args.cn2_i3c1_sdr_5mhz or args.cn2_dual_sdr_5mhz) and args.i3c2_route != 'cn2':
        parser.error('CN2 bench profiles require --i3c2-route cn2')
    generator = SOURCES[args.kind]
    if args.kind == 'event':
        result = generator(args.i3c2_route, args.cn2_sdr_12_5mhz, args.cn2_i3c1_sdr_5mhz, args.cn2_dual_sdr_5mhz)
    else:
        result = generator(args.i3c2_route) if args.kind in ROUTED_SOURCES else generator()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(result)
