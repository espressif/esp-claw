#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Check streamed PNG bytes with an independent Python decoder and CRC implementation."""
from pathlib import Path
import os
import struct
import subprocess
import tempfile
import zlib

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]

with tempfile.TemporaryDirectory(prefix='claw-png-') as directory:
    binary = Path(directory) / 'png-tests'
    subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-g',
                    '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-I' + str(HERE.parent / 'include'),
                    '-I' + str(ROOT / 'components/runtime/claw_lua_runtime/test_host/include'),
                    str(HERE / 'test_png.c'), str(HERE.parent / 'src/claw_png.c'), '-o', str(binary)], check=True)
    subprocess.run([binary, directory], check=True)
    rgb = bytes([0, 255, 0, 0, 0, 255, 0, 0, 0, 0, 255, 255, 255, 255])
    gray = bytes([0, 0, 0, 0, 37, 37, 37, 0, 129, 129, 129, 255, 255, 255])
    for format, expected in enumerate((rgb, rgb, rgb, rgb, gray)):
        data = (Path(directory) / f'{format}.png').read_bytes()
        assert data[:8] == b'\x89PNG\r\n\x1a\n'
        offset, compressed = 8, bytearray()
        while offset < len(data):
            size = struct.unpack_from('>I', data, offset)[0]
            kind, payload = data[offset + 4:offset + 8], data[offset + 8:offset + 8 + size]
            assert zlib.crc32(kind + payload) == struct.unpack_from('>I', data, offset + 8 + size)[0]
            if kind == b'IDAT': compressed.extend(payload)
            offset += size + 12
        assert zlib.decompress(compressed) == expected
    print('PNG: exact RGB565/RGB/BGR/gray pixels, CRC/DEFLATE, byte bounds, exclusive output and cancellation passed')
