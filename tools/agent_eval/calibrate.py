#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Calibrate the LLM judge against human labels.

export: write every judge verdict of the reports to a CSV; fill the human column with pass or fail.
agreement: read the filled CSV and print the agreement rate and the disagreements.
"""
from __future__ import annotations
import argparse
import csv
import json
from pathlib import Path
import sys

FIELDS = ('report', 'task', 'trial', 'check', 'judge', 'detail', 'human', 'note')
LABELS = ('pass', 'fail')
UNKNOWN = 'unknown'


def export(reports: list[Path], output: Path) -> int:
    rows = []
    for path in reports:
        report = json.loads(path.read_text(encoding='utf-8'))
        for result in report['results']:
            for check in (c for c in result['checks'] if c['kind'] == 'judge'):
                verdict = UNKNOWN if check['ok'] is None else LABELS[not check['ok']]
                rows.append(dict(report=path.name, task=result['id'], trial=result['trial'], check=check['name'],
                                 judge=verdict, detail=check['detail'], human='', note=''))
    with output.open('w', encoding='utf-8', newline='') as file:
        writer = csv.DictWriter(file, FIELDS)
        writer.writeheader()
        writer.writerows(rows)
    print(f'{len(rows)} verdicts written to {output}; render trajectories with review.py --all')
    return 0


def agreement(samples: Path) -> int:
    with samples.open(encoding='utf-8', newline='') as file:
        rows = [r for r in csv.DictReader(file) if r['human'].strip() in LABELS]
    if not rows:
        print('no rows labelled with pass or fail')
        return 1
    disagree = [r for r in rows if r['judge'] != r['human'].strip()]
    print(f'agreement {len(rows) - len(disagree)}/{len(rows)} = {1 - len(disagree) / len(rows):.2f}')
    for row in disagree:
        print(f'  {row["task"]}#{row["trial"]} {row["check"]}: judge {row["judge"]}, human {row["human"]} '
              f'{row["note"]}')
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest='command', required=True)
    exporter = commands.add_parser('export')
    exporter.add_argument('reports', type=Path, nargs='+')
    exporter.add_argument('-o', '--output', type=Path, required=True)
    scorer = commands.add_parser('agreement')
    scorer.add_argument('samples', type=Path)
    args = parser.parse_args()
    return export(args.reports, args.output) if args.command == 'export' else agreement(args.samples)


if __name__ == '__main__':
    sys.exit(main())
