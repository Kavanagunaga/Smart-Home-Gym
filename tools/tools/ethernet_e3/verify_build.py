"""Read-only E3 ELF layout, boot configuration and baseline digest verification."""
import argparse
import hashlib
import json
from pathlib import Path
import stat

from tools.ethernet_e1.verify_build import read_elf

ROOT = Path(__file__).resolve().parents[2]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('manifest', type=Path)
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text())
    for name, record in manifest.items():
        path = ROOT/name
        assert hashlib.sha256(path.read_bytes()).hexdigest() == record['sha256'], name
        assert stat.S_IMODE(path.stat().st_mode) == int(record['mode'], 8), name

    build = ROOT/'platform/FSBL/ranging_i3c_eth_e3'
    elf = build/'vl53l9-nucleo-n657_ETH_E3.elf'
    entry, sections, symbols = read_elf(elf)
    assert sections['.isr_vector']['address'] == 0x34180400
    assert 0x34180400 <= entry < 0x34200000 and entry & 1
    for name, start, size in [('.eth_desc', 0x34300000, 384), ('.eth_data', 0x34302000, 66688)]:
        assert sections[name] == dict(address=start, bytes=size, type=8), name
    bss = sections['.bss']
    assert bss['address'] + bss['bytes'] <= 0x34200000
    for name in ('rx_desc', 'tx_desc', 'tx_payload', 'rx_slots', 'g_eth_lwip_heap', 'g_i3c_transfer_storage'):
        assert symbols[name]['address'] % 32 == 0, name
    assert symbols['_Min_Heap_Size']['address'] == 0xc8000
    assert symbols['_Min_Stack_Size']['address'] == 0x30000
    assert symbols['g_i3c_transfer_storage']['bytes'] == 448
    for name in ('eth_e3_service', 'vl53l9_e3_stream', 'ETH1_IRQHandler',
                 'platform_i3c_dma_rx_prepare', 'platform_i3c_dma_rx_finish', 'platform_arm_frame_ready'):
        assert name in symbols, name
    for name in ('eth_e2_run', 'eth_e1_run', 'vl53l9_e2_capture', 'tx_kernel_enter', 'vTaskStartScheduler'):
        assert name not in symbols, name

    def launch(stage):
        workspace = json.loads((ROOT/f'ethernet-{stage}.code-workspace').read_text())
        return workspace['launch']['configurations'][0]

    e2, e3 = launch('e2'), launch('e3')
    changed = {'name', 'program', 'imagesAndSymbols'}
    assert {k: v for k, v in e2.items() if k not in changed} == {k: v for k, v in e3.items() if k not in changed}
    expected = '${workspaceFolder}/platform/FSBL/ranging_i3c_eth_e3/' + elf.name
    assert e3['program'] == expected
    assert list(e3['imagesAndSymbols'][0].values()) == [expected, expected]

    print(json.dumps(dict(preserved_files=len(manifest), entry=hex(entry),
        sections={n: sections[n] for n in ('.isr_vector', '.bss', '.eth_desc', '.eth_data')},
        sha256={p.name: hashlib.sha256(p.read_bytes()).hexdigest()
                for p in (elf, elf.with_suffix('.bin'), elf.with_suffix('.map'))}), indent=2))


if __name__ == '__main__':
    main()
