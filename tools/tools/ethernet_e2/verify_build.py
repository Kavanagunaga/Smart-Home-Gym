#!/usr/bin/env python3
"""Read-only E2 source, baseline and ELF/MAP checks. Never runs ARM firmware."""
import argparse
import difflib
import hashlib
import json
from pathlib import Path
import stat
import sys

ROOT=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT/'tools/ethernet_e1'))
from verify_build import function, read_elf


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--baseline-manifest',type=Path,default=ROOT/'.backups/ethernet_e2_baseline_20261118T060946Z_y07s1e9s/baseline_manifest.json')
    parser.add_argument('--json-output',type=Path)
    args=parser.parse_args()
    baseline=json.loads(args.baseline_manifest.read_text())
    for name,meta in baseline.items():
        path=ROOT/name
        assert hashlib.sha256(path.read_bytes()).hexdigest()==meta['sha256'],name+' changed'
        assert stat.S_IMODE(path.stat().st_mode)==int(meta['mode'],8),name+' mode changed'
    e2=ROOT/'platform/FSBL/eth_e2'
    original=(ROOT/'platform/FSBL/Core/Src/main.c').read_text()
    main_source=(e2/'Core/Src/main.c').read_text()
    for name in ['SystemClock_Config','PeriphCommonClock_Config','MX_TIM14_Init','MX_I3C1_Init',
                 'MX_I3C2_Init','MX_GPIO_Init','MX_GPDMA1_Init','MX_DCMIPP_Init',
                 'MX_LPUART1_UART_Init','SystemIsolation_Config']:
        assert function(original,name)==function(main_source,name),name+' changed'
    assert main_source.index('eth_e1_memory_configure();')<main_source.index('SCB_EnableDCache();')
    assert 'eth_e2_run(eth_memory_ok);' in main_source
    app=(e2/'Src/vl53l9_app_e2.c').read_text()
    old=(ROOT/'app/ranging_i3c/vl53l9_app.c').read_text()
    normalized=app.replace('void vl53l9_e2_capture(void) {','void vl53l9_app() {')
    diff=difflib.SequenceMatcher(None,old.splitlines(),normalized.splitlines(),autojunk=False)
    assert all(tag in ('equal','insert') for tag,*_ in diff.get_opcodes()),'Original sensor statements changed/reordered'
    assert app.index('transform_process_stream(')<app.index('depth_snapshot_capture(')
    assert 'ready_timestamp_us[process_index]' in app and 'last_processed_frame_counter' in app
    assert app.index('platform_i3c_dma_rx_finish(p_dev, true)')<app.index('vl53l9_get_frame_async_ack(')<app.index('vl53l9_stop(')
    assert 'stopped.fsm != 2U || stopped.command != 0U' in app
    for forbidden in ['udp_sendto','ethernetif_e1_poll','sys_check_timeouts','lwip_init']:
        assert forbidden not in app,'Networking on active acquisition path'
    network=(e2/'Src/eth_e2.c').read_text()
    assert network.index('vl53l9_e2_capture();')<network.index('eth_e1_security_configure()')<network.index('lwip_init()')<network.index('netif_add(')
    build=ROOT/'platform/FSBL/ranging_i3c_eth_e2'
    elf=build/'vl53l9-nucleo-n657_ETH_E2.elf'
    entry,sections,symbols=read_elf(elf)
    assert sections['.isr_vector']['address']==0x34180400
    assert sections['.bss']['address']+sections['.bss']['bytes']<0x34200000
    for section,base,end,size in [('.eth_desc',0x34300000,0x34302000,384),('.eth_data',0x34302000,0x34320000,66688)]:
        s=sections[section]
        assert s['type']==8 and s['address']==base and s['bytes']==size
        assert s['address']+s['bytes']<=end and s['address']%32==0 and s['bytes']%32==0
    for name in ['rx_desc','tx_desc']:
        s=symbols[name]; assert 0x34300000<=s['address'] and s['address']+s['bytes']<=0x34302000 and s['address']%32==0
    for name in ['rx_slots','tx_payload','g_eth_lwip_heap']:
        s=symbols[name]; assert 0x34302000<=s['address'] and s['address']+s['bytes']<=0x34320000 and s['address']%32==0
    for name in ['g_e2_snapshot','g_i3c_transfer_storage']:
        s=symbols[name]; assert s['address']%32==0 and s['address']+s['bytes']<0x34200000
    assert symbols['g_e2_snapshot']['bytes']==9120 # 9072 values + metadata/alignment; only values on wire.
    assert symbols['_end']['address']==0x34200000
    assert symbols['_Min_Heap_Size']['address']==0xc8000 and symbols['_Min_Stack_Size']['address']==0x30000
    for name in ['vl53l9_e2_capture','platform_assign_dynamic_address','vl53l9_get_frame_async',
                 'platform_arm_frame_ready','platform_i3c_dma_rx_prepare','platform_i3c_dma_rx_finish','ETH1_IRQHandler']:
        assert name in symbols,name+' missing'
    for name in ['vl53l9_app','eth_e1_run','g_lcd_layer_depth','g_lcd_layer_refl','tx_kernel_enter','nx_ip_create']:
        assert name not in symbols,name+' unexpectedly linked'
    assert b'VL53L9_ETH_TEST_V1' not in elf.read_bytes(),'E1 test sender linked into E2'
    map_text=(build/'vl53l9-nucleo-n657_ETH_E2.map').read_text()
    assert '.eth_desc' in map_text and '.eth_data' in map_text and 'g_e2_snapshot' in map_text
    old_launch=json.loads((ROOT/'ethernet-e1.code-workspace').read_text())['launch']['configurations'][0]
    launch=json.loads((ROOT/'ethernet-e2.code-workspace').read_text())['launch']['configurations'][0]
    for key in old_launch:
        if key not in ('name','program','imagesAndSymbols'): assert launch[key]==old_launch[key],key+' debug changed'
    assert launch['serverExtLoader']==[] and not launch.get('preBuild') and 'preLaunchTask' not in launch
    assert launch['program'].endswith('ranging_i3c_eth_e2/vl53l9-nucleo-n657_ETH_E2.elf')
    report={'baseline_files_and_modes_unchanged':len(baseline),'original_ToF_statements_preserved':True,
            'clock_GPIO_I3C_TIM14_functions_identical':True,'network_starts_after_checked_sensor_stop':True,
            'ELF':str(elf),'ELF_sha256':hashlib.sha256(elf.read_bytes()).hexdigest(),'entry':hex(entry),
            'sections':{n:sections[n] for n in ['.isr_vector','.text','.rodata','.data','.bss','.eth_desc','.eth_data']},
            'owned_storage':{n:symbols[n] for n in ['g_e2_snapshot','g_i3c_transfer_storage','rx_desc','tx_desc','rx_slots','tx_payload','g_eth_lwip_heap']},
            'heap_bytes':819200,'stack_bytes':196608,'hardware_executed':False}
    if args.json_output: args.json_output.write_text(json.dumps(report,indent=2)+'\n')
    print(json.dumps(report,indent=2))


if __name__=='__main__': main()
