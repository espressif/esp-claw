#
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
#
# SPDX-License-Identifier: Apache-2.0

"""Shrink Lua source for the SYSTEM image without changing its line numbers."""

from __future__ import annotations

import re

_LONG_BRACKET = re.compile(r'\[(=*)\[')
_SPACE = ' \t\f\v'
_TOKEN_STOP = _SPACE + '\r\n"\'[-'


class LuaCompactError(ValueError):
    pass


def _long_bracket_end(source: str, match: re.Match[str], what: str) -> int:
    close = ']' + match.group(1) + ']'
    end = source.find(close, match.end())
    if end < 0:
        raise LuaCompactError(f'unfinished long {what}')
    return end + len(close)


def _string_end(source: str, start: int) -> int:
    quote, i = source[start], start + 1
    while i < len(source):
        c = source[i]
        if c == '\\':
            escape = source[i + 1:i + 2]
            i += 2
            if escape == 'z':
                while i < len(source) and source[i] in _SPACE + '\r\n':
                    i += 1
            elif escape in ('\r', '\n') and source[i:i + 1] in ('\r', '\n') and source[i:i + 1] != escape:
                i += 1
        elif c == quote:
            return i + 1
        elif c in '\r\n':
            break
        else:
            i += 1
    raise LuaCompactError('unfinished string')


def compact_lua(source: str) -> str:
    """Drop indentation, comments and redundant blanks; strings and every line break are kept."""
    out: list[str] = []
    i, n = 0, len(source)
    if source.startswith('#'):
        i = source.find('\n')
        i = n if i < 0 else i
        out.append(source[:i])
    pending_space = False
    line_start = True

    def emit(text: str) -> None:
        nonlocal pending_space, line_start
        if pending_space and not line_start:
            out.append(' ')
        out.append(text)
        pending_space = line_start = False

    while i < n:
        c = source[i]
        if c == '\n' or (c == '\r' and not source.startswith('\r\n', i)):
            out.append('\n')
            pending_space, line_start = False, True
            i += 1
        elif c in _SPACE or c == '\r':
            pending_space = True
            i += 1
        elif source.startswith('--', i):
            match = _LONG_BRACKET.match(source, i + 2)
            if match:
                end = _long_bracket_end(source, match, 'comment')
                breaks = source.count('\n', i, end)
                if breaks:
                    out.append('\n' * breaks)
                    pending_space, line_start = False, True
                else:
                    pending_space = True
                i = end
            else:
                end = source.find('\n', i)
                i = n if end < 0 else end
                pending_space = False
        elif c == '[' and _LONG_BRACKET.match(source, i):
            end = _long_bracket_end(source, _LONG_BRACKET.match(source, i), 'string')
            emit(source[i:end])
            i = end
        elif c in '"\'':
            end = _string_end(source, i)
            emit(source[i:end])
            i = end
        else:
            end = i + 1
            while end < n and source[end] not in _TOKEN_STOP:
                end += 1
            emit(source[i:end])
            i = end
    return ''.join(out)
