#!/usr/bin/env python3
"""Actual pinned HAL RX/IRQ + actual adapter callbacks/poll under a host ownership model."""
import argparse
import os
from pathlib import Path
import re
import resource
import subprocess
import sys
import tempfile

ROOT=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT/'tests/ethernet_e1'))
from run_tx_tests import extract


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source',type=Path,default=ROOT/'platform/FSBL/eth_e2/Src/ethernetif_e2.c')
    parser.add_argument('--service-source',type=Path,default=ROOT/'platform/FSBL/eth_e2/Src/eth_e2.c')
    parser.add_argument('cases',nargs='*')
    args=parser.parse_args()
    resource.setrlimit(resource.RLIMIT_CORE,(0,0))
    source=args.source.read_text()
    hal=ROOT/'platform/FSBL/eth_vis/Drivers/STM32N6xx_HAL_Driver'
    hal_c=(hal/'Src/stm32n6xx_hal_eth.c').read_text();hal_h=(hal/'Inc/stm32n6xx_hal_eth.h').read_text()
    cmsis=(ROOT/'platform/Drivers/CMSIS/Device/ST/STM32N6xx/Include/stm32n657xx.h').read_text()
    stripped=re.sub(r'/\*.*?\*/','',hal_h+'\n'+cmsis,flags=re.S)
    constants='\n'.join(line for line in stripped.splitlines()
                        if re.match(r'#define\s+(?:ETH_[A-Za-z0-9_]+|HAL_ETH_(?:ERROR|STATE)_[A-Za-z0-9_]+)\s+',line)
                        and not line.endswith('\\'))
    for name,value in re.findall(r'(HAL_ETH_ERROR_DMA(?:_CH[01])?)\s*=\s*(0x[0-9A-Fa-f]+U)',hal_h):
        constants+='\n#define '+name+' '+value
    constants+='\n'+re.search(r'#define INCR_RX_DESC_INDEX.*?\} while \(0\)',hal_c,re.S).group(0)
    state=re.search(r'typedef uint32_t HAL_ETH_StateTypeDef;',hal_h).group(0)
    fixture=(Path(__file__).parent/'rx_fixture.c.in').read_text()
    fixture=fixture.replace('/* VENDOR_CONSTANTS */',constants).replace('/* HAL_STATE_TYPE */',state)
    begin=source.index('typedef struct {');end=source.index('static void rx_free(')
    storage=source[begin:end]
    if 'poll_calls' not in storage:
        storage+='\nstatic unsigned poll_calls; /* Legacy E1 has no poll metric. */\n'
    fixture=fixture.replace('/* DRIVER_STORAGE */',storage)
    fixture=fixture.replace('/* APP_SERVICE */',extract(
        args.service_source.read_text(),r'^static void service\(void\)'))
    if 'static bool link_read_poll(' in source:
        fixture='#define HAVE_LINK_SCHEDULER 1\n'+fixture
        phy_code=source[source.index('static lan8742_Object_t phy;'):source.index('static int32_t phy_io_init(')]
        phy_code+='\n'+extract(source,r'^bool ethernetif_e1_link_poll\(struct netif \*netif\)').replace('ethernetif_e1_link_poll(', 'actual_link_poll(')
        vendor_phy=(ROOT/'platform/FSBL/eth_vis/Drivers/lan8742/lan8742.c').read_text()
        phy_code+='\n'+extract(vendor_phy,r'^int32_t LAN8742_GetLinkState\(lan8742_Object_t \*pObj\)')
        fixture=fixture.replace('/* PHY_SCHEDULER */',phy_code)
    declarations=[r'^static void rx_free\(struct pbuf \*p\)',r'^void HAL_ETH_RxAllocateCallback\(uint8_t \*\*buffer\)',
                  r'^void HAL_ETH_RxLinkCallback\(void \*\*start, void \*\*end, uint8_t \*buffer, uint16_t length\)',
                  r'^void HAL_ETH_TxFreeCallback\(uint32_t \*buffer\)',r'^void HAL_ETH_RxCpltCallback\(ETH_HandleTypeDef \*heth\)',
                  r'^void HAL_ETH_TxCpltCallback\(ETH_HandleTypeDef \*heth\)',r'^void HAL_ETH_ErrorCallback\(ETH_HandleTypeDef \*heth\)']
    fixture=fixture.replace('/* CALLBACKS */','\n'.join(extract(source,d) for d in declarations))
    for marker,pattern in [('HAL_READ',r'^HAL_StatusTypeDef HAL_ETH_ReadData\(ETH_HandleTypeDef \*heth, void \*\*pAppBuff\)'),
                           ('HAL_UPDATE',r'^static void ETH_UpdateDescriptor\(ETH_HandleTypeDef \*heth\)'),
                           ('HAL_IRQ',r'^void HAL_ETH_IRQHandler\(ETH_HandleTypeDef \*heth\)')]:
        fixture=fixture.replace('/* '+marker+' */',extract(hal_c,pattern))
    for marker,pattern in [('LINKOUTPUT',r'^static err_t e1_linkoutput\(struct netif \*netif, struct pbuf \*p\)'),
                           ('FAILED_QUERY',r'^bool ethernetif_e1_failed\(void\)'),
                           ('POLL',r'^void ethernetif_e1_poll\(struct netif \*netif\)')]:
        fixture=fixture.replace('/* '+marker+' */',extract(source,pattern))
    if 'void ethernetif_e2_tx_poll(void)' in source:
        fixture='#define HAVE_ASYNC_TX 1\n'+fixture
        fixture=fixture.replace('/* TX_POLL */',extract(source,r'^void ethernetif_e2_tx_poll\(void\)'))
    names=args.cases or ['rbu_containment','channel1_drain','fatal_history','pool_lifetime',
                        'rbu_without_pool_exhaustion','no_packet_is_not_error','both_rings',
                        'pool_rebuild_after_release','error_during_replenish','tx_success','tx_rbu_on_completion',
                        'startup_first_poll','tail_boundary','ring_wrap_both_channels']
    if 'void ethernetif_e2_tx_poll(void)' in source:
        if not args.cases:names+=['tx_backpressure','tx_timeout','rx_during_tx','input_tx_backpressure']
    if 'HAVE_LINK_SCHEDULER' in fixture and not args.cases:
        names+=['mac_start_first_poll','phy_nonblocking','phy_timeout','phy_matches_vendor','link_loss_containment']
    if 'void ethernetif_e2_irq_capture(void)' in source:
        fixture='#define HAVE_FIRST_CAPTURE 1\n'+fixture
        snapshot=extract(source,r'^static void capture_irq_snapshot\(bool after_hal\)')
        fixture=fixture.replace('/* IRQ_CAPTURE */',snapshot+'\n'+extract(source,r'^void ethernetif_e2_irq_capture\(void\)'))
        if not args.cases:names+=['first_irq_immutable','mac_callback_history','late_irq_flag_fallback']
    failures=0
    with tempfile.TemporaryDirectory(prefix='e2-rx-tests-') as directory:
        c=Path(directory)/'rx.c';binary=c.with_suffix('');c.write_text(fixture)
        subprocess.run(['gcc','-std=c11','-g','-O1','-fno-pie','-no-pie','-Wall','-Wextra',
                        '-Wno-pointer-to-int-cast','-Wno-int-to-pointer-cast','-Wno-unused-function','-Wno-unused-variable',
                        '-fsanitize=address,undefined','-fno-sanitize-recover=all',
                        '-I'+str(ROOT/'platform/FSBL/eth_e2/Inc'),
                        '-I'+str(ROOT/'platform/FSBL/eth_vis/Drivers/lan8742'),str(c),'-o',str(binary)],check=True)
        env=os.environ.copy();env['ASAN_OPTIONS']='detect_leaks=0:halt_on_error=1'
        for name in names:
            r=subprocess.run([str(binary),name],capture_output=True,text=True,timeout=5,env=env)
            print(('PASS ' if r.returncode==0 else 'FAIL ')+name)
            if r.returncode:failures+=1;print(r.stdout+r.stderr)
    print(f'{len(names)-failures}/{len(names)} passed')
    return bool(failures)


if __name__=='__main__':raise SystemExit(main())
