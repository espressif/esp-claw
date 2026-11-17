#!/usr/bin/env python3
"""Offline acceptance of board isolation, retained layout and update scope."""
import argparse
import json
from pathlib import Path
import re
import struct


def check(build, mosaico):
    config = json.loads((build / 'config/sdkconfig.json').read_text())
    description = json.loads((build / 'project_description.json').read_text())
    files = json.loads((build / 'flasher_args.json').read_text())['flash_files']
    components = set(description['build_components'])
    integration = {'esp_iris', 'esp_mosaico_app_recovery', 'esp_mosaico_boot', 'mosaico_integration'}
    if not mosaico:
        assert not components & integration, components & integration
        assert config['PARTITION_TABLE_OFFSET'] == 0x9000
        assert any(Path(file).name == 'storage.bin' for file in files.values())
        print('Non-Mosaico isolation: PASS (no Iris, original offset and DATA flash retained)')
        return
    assert integration <= components, integration - components
    assert config['ESP_BOARD_NAME'] == 'esp_mosaico'
    assert config['PARTITION_TABLE_OFFSET'] == 0x8000
    assert config['ESP_IRIS_TRANSPORT_USB'] and config['ESP_IRIS_DATA_LINK']
    assert not config.get('ESP_IRIS_TRANSPORT_UART')
    assert not config.get('ESP_IRIS_TRANSPORT_USB_SERIAL_JTAG')
    assert not config.get('ESP_MOSAICO_APP_AUTO_ACCEPT')
    assert config['ESP_IRIS_NVS_PARTITION_NAME'] == 'sysmeta'
    assert config['ESP_IRIS_RECOVERY_ABI'] == 2
    assert not config.get('ESP_IRIS_OTA')
    assert not config.get('APP_CLAW_LUA_MODULE_CAMERA')
    assert config['I2S_ISR_IRAM_SAFE'], 'I2S ISR state must stay in internal RAM'
    assert config['ESP_WIFI_STATIC_RX_BUFFER_NUM'] >= 16
    assert config['ESP_WIFI_DYNAMIC_RX_BUFFER_NUM'] >= config['ESP_WIFI_STATIC_RX_BUFFER_NUM']
    assert 16 <= config['ESP_WIFI_RX_BA_WIN'] <= config['ESP_WIFI_STATIC_RX_BUFFER_NUM']
    # Verify the linked image, since source-only checks miss an unused patch or
    # a second SDK object that silently restores the original lock aliases.
    link_map = (build / 'edge_agent.map').read_text()
    lock_addresses = {}
    for name in ('sfp', 'env', 'malloc'):
        symbol = f'__lock___{name}_recursive_mutex'
        match = re.search(r'^\s*(0x[0-9a-f]+)\s+' + symbol + r'\s*$', link_map, re.MULTILINE)
        assert match, f'Missing Newlib lock: {symbol}'
        lock_addresses[name] = int(match[1], 16)
    assert lock_addresses['sfp'] not in (lock_addresses['env'], lock_addresses['malloc']), lock_addresses
    sources = [Path(entry['file']).resolve() for entry in json.loads((build / 'compile_commands.json').read_text())]
    for component, relative in [('esp_libc', 'src/locks.c'), ('esp_lcd', 'spi/esp_lcd_panel_io_spi.c')]:
        patched = build / 'mosaico_idf_compat' / component / relative
        assert patched in sources, f'SDK workaround not compiled: {patched}'
        assert sum(path.name == patched.name for path in sources) == 1, f'Duplicate SDK source: {patched.name}'
    offsets = {int(offset, 0): Path(file).name for offset, file in files.items()}
    assert offsets[0x210000] == 'edge_agent.bin'
    assert offsets[0x810000] == 'system.bin'
    assert 0x20000 not in offsets and 0xb10000 not in offsets
    assert 'storage.bin' not in offsets.values()
    partitions = {}
    binary = (build / 'partition_table/partition-table.bin').read_bytes()
    for index in range(0, len(binary), 32):
        entry = binary[index:index + 32]
        if entry[:2] != b'\xaaP':
            break
        _, kind, subtype, offset, size, label, _ = struct.unpack('<HBBII16sI', entry)
        partitions[label.rstrip(b'\0').decode()] = (kind, subtype, offset, size)
    assert partitions['vibe_mode'] == (0, 0x20, 0x20000, 0x1c0000)
    assert partitions['sysmeta'] == (1, 2, 0xc000, 0x14000)
    assert partitions['coredump'] == (1, 3, 0x1e0000, 0x20000)
    assert partitions['storage'] == (1, 0x81, 0xb10000, 0x4f0000)
    assert (build / 'bootloader/bootloader.bin').stat().st_size <= 0x6000
    assert (build / 'edge_agent.bin').stat().st_size <= partitions['main_app'][3]
    for target, count in [('system-update-bundle', 3), ('mosaico-install-bundle', 4)]:
        manifest_path = build / target / 'manifest.json'
        if not manifest_path.exists():
            continue
        manifest = json.loads(manifest_path.read_text())
        images = manifest['components']
        assert len(images) == count
        writes = {image['target_offset'] for image in images}
        assert writes == {0x8000, 0x210000, 0x810000} | ({0xb10000} if count == 4 else set())
    print('Mosaico retained layout, USB ownership and DATA-preserving flash: PASS')
    print('Mosaico Newlib FILE-pool lock isolation, internal driver state and Wi-Fi RX profile: PASS')


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('build', type=Path)
    parser.add_argument('--other-board', action='store_true')
    args = parser.parse_args()
    check(args.build.resolve(), not args.other_board)
