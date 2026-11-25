# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Strict offline data I/O; no firmware calls or network access."""
import hashlib
import json
import os
from pathlib import Path
import tempfile


class MigrationError(ValueError):
    pass


def unique(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise MigrationError(f'duplicate JSON key: {key}')
        result[key] = value
    return result


def loads(text):
    return json.loads(text, object_pairs_hook=unique,
                      parse_constant=lambda value: (_ for _ in ()).throw(MigrationError('nonfinite JSON number')))


def encoded(value):
    return (json.dumps(value, ensure_ascii=False, indent=2, allow_nan=False) + '\n').encode()


def document(path, limit=256 * 1024):
    if path.stat().st_size > limit:
        raise MigrationError(f'{path.name}: document exceeds {limit} bytes')
    return loads(path.read_text(encoding='utf-8'))


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def safe_relative(value):
    path = Path(value)
    if not value or path.is_absolute() or any(x in ('..', '.') for x in value.split('/')) or '\\' in value:
        raise MigrationError(f'unsafe relative path: {value}')
    return path


def no_links(path):
    path = path.absolute()
    for ancestor in (path, *path.parents):
        if ancestor.is_symlink():
            raise MigrationError(f'symlinks are unsupported: {ancestor}')
    return path


def inventory(root):
    no_links(root)
    if not root.is_dir():
        raise MigrationError('DATA must be an existing directory')
    result = {}
    for path in sorted(root.rglob('*')):
        if path.is_symlink() or not (path.is_file() or path.is_dir()):
            raise MigrationError(f'unsupported DATA entry: {path.relative_to(root)}')
        if path.is_file():
            result[path.relative_to(root).as_posix()] = digest(path)
    return result


def separate(a, b):
    a, b = a.resolve(), b.resolve()
    if a == b or a in b.parents or b in a.parents:
        raise MigrationError('input, bundle, backup and installation roots must be separate')


def atomic_write(path, data):
    no_links(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, temporary = tempfile.mkstemp(prefix='.lua-migrate-', dir=path.parent)
    try:
        with os.fdopen(fd, 'wb') as stream:
            stream.write(data)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary, path)
        directory = os.open(path.parent, os.O_RDONLY)
        try:
            os.fsync(directory)
        finally:
            os.close(directory)
    finally:
        if os.path.exists(temporary):
            os.unlink(temporary)
