#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Combine firmware section sizes and reproducible device measurements as JSON."""
from __future__ import annotations
import argparse
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess


def static_sizes(folder: Path):
    data = (folder / 'system.bin').read_bytes()
    sector_bytes = struct.unpack_from('<H', data, 11)[0]
    sectors_per_cluster = data[13]
    reserved = struct.unpack_from('<H', data, 14)[0]
    fats, root_entries = data[16], struct.unpack_from('<H', data, 17)[0]
    sectors = struct.unpack_from('<H', data, 19)[0] or struct.unpack_from('<I', data, 32)[0]
    fat_sectors = struct.unpack_from('<H', data, 22)[0]
    if not sector_bytes or not sectors_per_cluster or not fat_sectors:
        raise ValueError('Expected a plain FAT12/16 SYSTEM image')
    clusters = (sectors - reserved - fats * fat_sectors - (root_entries * 32 + sector_bytes - 1) // sector_bytes) // sectors_per_cluster
    if clusters >= 65525:
        raise ValueError('FAT32 SYSTEM images are not supported by this report parser')
    fat = data[reserved * sector_bytes:(reserved + fat_sectors) * sector_bytes]
    used = 0
    for index in range(2, clusters + 2):
        if clusters < 4085:
            entry = int.from_bytes(fat[index * 3 // 2:index * 3 // 2 + 2], 'little')
            entry = entry >> 4 if index & 1 else entry & 0xfff
        else:
            entry = int.from_bytes(fat[index * 2:index * 2 + 2], 'little')
        used += bool(entry)
    table = subprocess.check_output(['readelf', '-SW', str(folder / 'edge_agent.elf')], text=True)
    names = {'.dram0.data', '.dram0.bss', '.ext_ram.bss', '.iram0.text', '.flash.text', '.flash.rodata'}
    sections = {name: int(size, 16) for name, size in re.findall(
        r'\[\s*\d+\]\s+(\S+)\s+\S+\s+[0-9a-f]+\s+[0-9a-f]+\s+([0-9a-f]+)', table) if name in names}
    config_path = folder / 'sdkconfig'
    if not config_path.exists() and (folder / 'project_description.json').exists():
        config_path = Path(json.loads((folder / 'project_description.json').read_text())['config_file'])
    selected = {}
    if config_path.exists():
        for line in config_path.read_text().splitlines():
            if re.match(r'^CONFIG_(IDF_TARGET=|ESP_BOARD_NAME=|FREERTOS_NUMBER_OF_CORES=|CLAW_LUA_|APP_(?:MCP|LUA_MODULE_MCP))', line) and '=' in line:
                key, value = line.split('=', 1)
                selected[key] = value
    return dict(application_bin_bytes=(folder / 'edge_agent.bin').stat().st_size,
                application_elf_sha256=hashlib.sha256((folder / 'edge_agent.elf').read_bytes()).hexdigest(),
                sdkconfig_sha256=hashlib.sha256(config_path.read_bytes()).hexdigest() if config_path.exists() else None, configuration=selected,
                system_image_bytes=len(data), system_allocated_cluster_bytes=used * sector_bytes * sectors_per_cluster,
                internal_static_bytes=sections['.dram0.data'] + sections['.dram0.bss'], sections=sections)


def summarize_measurement(value):
    heap = value['after_heap']
    idle = sum(task['percent_one_core'] for task in value['task_cpu'] if task['name'].startswith('IDLE'))
    http = [task for task in value['task_cpu'] if task['name'] == 'httpd']
    return dict(free_internal_bytes=heap['free_internal_bytes'], free_spiram_bytes=heap['free_spiram_bytes'],
                task_count=len(value['after_tasks']['tasks']),
                http_tasks=http, http_cpu_percent_one_core=sum(task['percent_one_core'] for task in http),
                device_cpu_busy_percent_two_cores=100 - idle / 2,
                sample_ms=value['elapsed_device_ms'], requests=value['requests'],
                observed_requests_per_second=1000 * value['requests'] / value['elapsed_device_ms'])


def main(args):
    output = dict(generated_at=datetime.now(timezone.utc).isoformat(), board='esp_mosaico', chip='esp32s31',
                  protocol_profile='2025-03-26 / 2025-06-18 / 2025-11-25',
                  configurations=dict(disabled='Original configuration: MCP client/server both compiled out',
                                      legacy='Original server implementation compiled in; object created, listener not started',
                                      new='Native development server, automatic listener and mDNS; same Runtime budgets'),
                  static={key: static_sizes(path) for key, path in [('disabled', args.baseline), ('legacy', args.legacy), ('new', args.build)]})
    output['measurements'] = {}
    for tag in ['disabled-idle', 'legacy-idle', 'new-idle', 'new-poll']:
        value = json.loads((args.evidence / (tag + '.json')).read_text())
        output['measurements'][tag] = summarize_measurement(value)
    output['verification'] = {}
    for name in ['final-device', 'repeat-device', 'sdk']:
        value = json.loads((args.evidence / (name + '.json')).read_text())
        output['verification'][name] = value if name == 'sdk' else dict(
            ok=value['ok'], checks=len(value['checks']), duration_seconds=value['duration_seconds'],
            boot_id_before=value['before']['boot_id'], boot_id_after=value['after']['boot_id'],
            memory_before=value['before']['memory'], memory_saturated=value['saturated']['memory'], memory_after=value['after']['memory'])
    new = output['static']['new']
    final_memory = json.loads((args.evidence / 'final-memory.json').read_text())
    http_tasks = output['measurements']['new-poll']['http_tasks']
    if http_tasks:
        target = max(http_tasks, key=lambda task: task['percent_one_core'])
        stack = next(task['stack_free_min_bytes'] for task in final_memory['tasks'] if task['task_number'] == target['id'])
        output['mcp_http_stack'] = dict(task_number=target['id'], configured_bytes=12288,
                                        observed_minimum_free_bytes=stack, observed_peak_used_bytes=12288-stack)
    for name in ['final-device', 'repeat-device']:
        case = output['verification'][name]
        case['four_job_extra_internal_bytes'] = case['memory_before']['internal_free'] - case['memory_saturated']['internal_free']
        case['four_job_extra_spiram_bytes'] = case['memory_before']['psram_free'] - case['memory_saturated']['psram_free']
    output['firmware_identity_verified'] = output['static']['new']['application_elf_sha256'] == json.loads((args.evidence / 'final-status.json').read_text())['device']['firmware_sha256']
    assert output['firmware_identity_verified'], 'Measured firmware does not match the final build'
    expected_logs = {
        'native_sanitizers': ('host-tests.log', ['MCP server tests passed']),
        'runtime_business': ('runtime-tests.log', ['business module tests passed: brave', 'business module tests passed: tavily', 'business module tests passed: bocha']),
        'client_regression': ('client-tests.log', ['MCP tests passed']),
        'board': ('board-check.log', ['DATA-preserving flash: PASS', 'internal static DRAM:']),
        'reference_generation': ('reference-generation.log', ['OK']),
        'docs': ('docs-build.log', ['[build] Complete!']),
        'architecture': ('architecture-build.log', ['built in']),
    }
    output['validation'] = {}
    for name, (filename, markers) in expected_logs.items():
        log = (args.evidence / filename).read_text()
        assert all(marker in log for marker in markers), f'Missing validation evidence: {filename}'
        output['validation'][name] = dict(status='passed', evidence=filename)
    assert new['internal_static_bytes'] <= 52240
    output['validation']['board_budget_bytes'] = 52240
    output['validation']['rendered_storage_view'] = 'storage.png'
    assert (args.evidence / 'storage.png').is_file()
    output['deltas'] = {}
    for baseline in ['disabled', 'legacy']:
        old = output['static'][baseline]
        output['deltas'][baseline] = {key: new[key] - old[key] for key in ['application_bin_bytes', 'system_allocated_cluster_bytes', 'internal_static_bytes']}
        old_heap, new_heap = output['measurements'][baseline + '-idle'], output['measurements']['new-idle']
        output['deltas'][baseline].update(internal_heap_extra_used_bytes=old_heap['free_internal_bytes'] - new_heap['free_internal_bytes'],
                                          spiram_heap_extra_used_bytes=old_heap['free_spiram_bytes'] - new_heap['free_spiram_bytes'],
                                          additional_tasks=new_heap['task_count'] - old_heap['task_count'])
    output['notes'] = [
        'All images use the same board, pinned ESP-IDF and partition layout. Routine installs preserve writable DATA and NVS.',
        'Legacy comparison includes a created server object but no listener; the new configuration includes its active HTTP/mDNS listener.',
        'Heap measurements use identical Iris task/heap collection. Runtime task snapshots cause transient diagnostic allocations.',
        'Whole-device CPU varies with Wi-Fi and display activity. HTTP task CPU is reported in percent of one core; polling is up to 5 Hz, with actual rate recorded.',
        'Retained job history and log rings account for post-test heap use; peak/minimum values include boot, networking and diagnostics.',
        'The fixed-size SYSTEM image is unchanged in size. Allocated FAT cluster bytes reflect the documentation/catalogue increase.',
        'SDK interoperability uses official Python mcp 1.x, matching the explicitly advertised 2025 protocol profile.',
        'Development mode is opt-in and retains trusted-LAN access; OAuth and the 2026 protocol lifecycle are not implemented.'
    ]
    cleanup = args.evidence / 'cleanup.json'
    if cleanup.exists():
        output['test_artifact_cleanup'] = json.loads(cleanup.read_text())
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(output, ensure_ascii=False, indent=2) + '\n')
    print(json.dumps(output['deltas'], indent=2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--baseline', type=Path, required=True)
    parser.add_argument('--legacy', type=Path, required=True)
    parser.add_argument('--build', type=Path, required=True)
    parser.add_argument('--evidence', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    main(parser.parse_args())
