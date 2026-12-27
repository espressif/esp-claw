#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Summarize App development validation and controlled firmware measurements."""
from __future__ import annotations

import argparse
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
from statistics import median

from report import static_sizes, summarize_measurement


def generate(build: Path, evidence: Path, baseline_report: Path, output: Path):
    def read(suffix):
        return json.loads((evidence / ('esp-claw-app-mcp-' + suffix)).read_text())

    def retained(path):
        return dict(path=str(path), bytes=path.stat().st_size,
                    sha256=hashlib.sha256(path.read_bytes()).hexdigest())

    old = json.loads(baseline_report.read_text())['static']['dynamic']
    new = static_sizes(build)
    result = dict(generated_at=datetime.now(timezone.utc).isoformat(),
                  board='esp_mosaico', chip='esp32s31',
                  device_id='4553502d4952495301001c2904d0b8e2',
                  endpoint='http://192.168.1.216:18791/mcp',
                  comparison='App development added to the existing dynamic MCP/Lua server',
                  static=dict(before=old, after=new),
                  baseline_report=str(baseline_report), measurements={}, verification={})
    static_delta = {key: new[key] - old[key] for key in [
        'application_bin_bytes', 'system_allocated_cluster_bytes', 'internal_static_bytes']}
    static_delta['sections'] = {name: new['sections'][name] - value
                               for name, value in old['sections'].items()}
    result['static_delta'] = static_delta
    for profile, image in [('baseline-cold', old), ('final-cold', new)]:
        identity, network = read(profile + '-status.json'), read(profile + '-network.json')
        assert identity['device']['firmware_sha256'] == image['application_elf_sha256']
        assert network['runtime_ready'] and network['wifi_connected']
        samples = []
        for index in range(1, 4):
            suffix = f'{profile}-idle-{index}.json'
            raw = read(suffix)
            assert raw['before_heap']['boot_id'] == raw['after_heap']['boot_id'] == identity['boot_id']
            sample = summarize_measurement(raw)
            sample.update(total_internal_bytes=raw['after_heap']['total_internal_bytes'],
                          total_spiram_bytes=raw['after_heap']['total_spiram_bytes'],
                          iris_boot_id=identity['boot_id'], raw_evidence=suffix)
            samples.append(sample)
        summary = {key: median(sample[key] for sample in samples) for key in [
            'free_internal_bytes', 'free_spiram_bytes', 'total_internal_bytes',
            'total_spiram_bytes', 'task_count', 'http_cpu_percent_one_core']}
        summary['free_internal_range_bytes'] = [min(s['free_internal_bytes'] for s in samples),
                                                max(s['free_internal_bytes'] for s in samples)]
        summary['free_spiram_range_bytes'] = [min(s['free_spiram_bytes'] for s in samples),
                                              max(s['free_spiram_bytes'] for s in samples)]
        result['measurements'][profile] = dict(summary=summary, samples=samples,
            firmware_identity_verified=True, station_ip=network['ip'], wifi_mode=network['wifi_mode'])
    before = result['measurements']['baseline-cold']['summary']
    after = result['measurements']['final-cold']['summary']
    internal_extra = before['free_internal_bytes'] - after['free_internal_bytes']
    psram_extra = before['free_spiram_bytes'] - after['free_spiram_bytes']
    xip_extra = before['total_spiram_bytes'] - after['total_spiram_bytes']
    result['controlled_idle_delta'] = dict(
        internal_heap_extra_used_bytes=internal_extra,
        internal_total_extra_used_including_static_bytes=internal_extra + static_delta['internal_static_bytes'],
        spiram_extra_used_including_xip_bytes=psram_extra,
        spiram_total_heap_reduction_bytes=xip_extra,
        spiram_dynamic_heap_extra_used_bytes=psram_extra - xip_extra,
        additional_tasks=after['task_count'] - before['task_count'])
    for name in ['device-final', 'persistence', 'lua-regression', 'sdk']:
        case = read(name + '.json')
        assert case['ok'], name
        result['verification'][name] = dict(ok=True, checks=len(case['checks']),
            evidence=retained(evidence / ('esp-claw-app-mcp-' + name + '.json')))
    case = read('device-final.json')
    assert not case['cleanup_errors']
    assert case['before']['boot_id'] == case['after']['boot_id']
    result['verification']['device-final'].update(
        no_unexpected_restart=True, cleanup_errors=case['cleanup_errors'],
        optional_captures_unavailable=case.get('unavailable_optional_captures', []))
    sdk = read('sdk.json')
    result['verification']['sdk'].update(version=sdk['sdk'], protocol=sdk['protocol'])
    markers = {
        'host.log': ['MCP App project, binary upload, validation, lifecycle, revision and rollback tests passed',
                     'MCP server tests passed'],
        'runtime.log': ['business module tests passed: brave', 'business module tests passed: tavily',
                        'business module tests passed: bocha'],
        'reference-tests.log': ['OK'],
        'doc-lines.log': ['0 error'],
        'docs-build.log': ['[build] Complete!'],
        'architecture-validate.log': ['✓ Valid'],
        'architecture-build.log': ['built in'],
        'build.log': ['Project build complete'],
        'board-check.log': ['DATA-preserving flash: PASS', 'internal static DRAM: 51128'],
    }
    result['validation'] = {}
    for suffix, expected in markers.items():
        path = evidence / ('esp-claw-app-mcp-' + suffix)
        log = path.read_text()
        assert all(marker in log for marker in expected), suffix
        result['validation'][suffix] = retained(path)
    result['device_screenshot'] = retained(evidence / 'esp-claw-app-mcp-device-final-app-running.png')
    result['rendered_architecture'] = retained(evidence / 'app_packages.png')
    result['poll_measurement'] = summarize_measurement(read('poll.json'))
    result['state_ownership'] = dict(
        new_internal_static_bytes=static_delta['internal_static_bytes'],
        new_external_static_bytes=static_delta['sections']['.ext_ram.bss'],
        added_worker_tasks=0,
        app_service='Application-owned dynamic object and mutex, borrowing the existing Lua Runtime.',
        synchronization='FreeRTOS mutexes/control state remain dynamically allocated in internal RAM.',
        xip='This SDK copies code and rodata into PSRAM; their growth reduces the available PSRAM heap.')
    result['notes'] = [
        'Both firmware archives preserve DATA/NVS and were identified by ELF SHA on device before sampling.',
        'Same station credentials, AP+STA mode, board, pinned ESP-IDF, Runtime budgets and partition layout.',
        'Each profile waited 30 seconds after identity/network checks, then took three idle samples using the same Iris diagnostics.',
        'Idle deltas use medians; Wi-Fi and diagnostics can vary. Ranges are retained and these are whole-device observations, not allocator attribution.',
        'The earlier unsynchronized idle samples are retained as evidence but excluded from controlled deltas.',
        'App verification covers binary/nested uploads, local require, display use/release, revisions, update, failure, cancellation and uninstall.',
        'Persistence verification deliberately restarts the board; this is separate from the no-unexpected-restart App test.',
        'Native App PNG capture succeeded. Optional Iris screen-mirror capture was unavailable and is not counted as a verified screenshot.',
        'Package replacement rolls back ordinary failures; power loss between directory renames requires manual recovery from the hidden previous directory.',
        'Development mode retains opt-in trusted-LAN access and the existing bounded 2025 MCP protocol profile.'
    ]
    assert static_delta['internal_static_bytes'] == 0
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(json.dumps(result, ensure_ascii=False, indent=2) + '\n')
    print(json.dumps(dict(report=str(output), static_delta=static_delta,
                          controlled_idle_delta=result['controlled_idle_delta']), ensure_ascii=False, indent=2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build', type=Path, required=True)
    parser.add_argument('--evidence', type=Path, required=True)
    parser.add_argument('--baseline-report', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    generate(args.build, args.evidence, args.baseline_report, args.output)
