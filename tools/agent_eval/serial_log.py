# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Live serial console capture with reconnect handling and per-line UTC timestamps."""
from __future__ import annotations
from datetime import datetime, timezone
import os
from pathlib import Path
import select
import threading

try:
    import termios
except ImportError:  # pragma: no cover - Windows fallback
    termios = None

DEFAULT_BAUD = 115200
READ_TIMEOUT_S = 0.25
RECONNECT_S = 1.0
READ_CHUNK_BYTES = 4096


def _timestamp() -> str:
    return datetime.now(timezone.utc).isoformat(timespec='milliseconds').replace('+00:00', 'Z')


def _configure_posix(fd: int, baud: int) -> None:
    if termios is None:
        return
    speed = getattr(termios, f'B{baud}', None)
    if speed is None:
        raise ValueError(f'unsupported baud rate: {baud}')
    attrs = termios.tcgetattr(fd)
    # Raw 8N1 input; clear HUPCL so closing the port does not drop DTR/reset USB-UART bridges.
    attrs[0] &= ~(termios.IGNBRK | termios.BRKINT | termios.PARMRK | termios.ISTRIP
                  | termios.INLCR | termios.IGNCR | termios.ICRNL | termios.IXON | termios.IXOFF)
    attrs[1] &= ~termios.OPOST
    attrs[2] = (attrs[2] & ~(termios.CSIZE | termios.PARENB | termios.CSTOPB | termios.HUPCL)) | termios.CS8 | termios.CLOCAL | termios.CREAD
    attrs[3] &= ~(termios.ECHO | termios.ECHONL | termios.ICANON | termios.ISIG | termios.IEXTEN)
    attrs[4] = speed
    attrs[5] = speed
    attrs[6][termios.VMIN] = 0
    attrs[6][termios.VTIME] = 0
    termios.tcsetattr(fd, termios.TCSANOW, attrs)


class SerialLogger:
    """Background daemon that streams a device serial console to disk."""

    def __init__(self, port: str, path: Path, baud: int = DEFAULT_BAUD):
        if termios is not None and getattr(termios, f'B{baud}', None) is None:
            raise ValueError(f'unsupported baud rate: {baud}')
        self.port = port
        self.path = path
        self.baud = baud
        self._lock = threading.Lock()
        self._stop = threading.Event()
        self._file = None
        self._initial_fd: int | None = None
        self._thread: threading.Thread | None = None

    def __enter__(self) -> SerialLogger:
        self.path.parent.mkdir(parents=True, exist_ok=True)
        self._file = self.path.open('a', encoding='utf-8', buffering=1)
        self._write_line(f'[eval] serial capture opened ({self.port} @ {self.baud})')
        if termios is not None:
            self._initial_fd = self._try_open_posix()
        self._thread = threading.Thread(target=self._run, name=f'serial-{Path(self.port).name}', daemon=True)
        self._thread.start()
        return self

    def __exit__(self, *args) -> None:
        self._stop.set()
        if self._thread is not None:
            self._thread.join(timeout=2.0)
            self._thread = None
        if self._initial_fd is not None:
            try:
                os.close(self._initial_fd)
            except OSError:
                pass
            self._initial_fd = None
        with self._lock:
            if self._file is not None:
                self._file.write(f'{_timestamp()} [eval] serial capture closed\n')
                self._file.flush()
                self._file.close()
                self._file = None

    def mark(self, text: str) -> None:
        self._write_line(f'=== [eval] {text} ===')

    def _write_line(self, line: str) -> None:
        with self._lock:
            if self._file is not None:
                self._file.write(f'{_timestamp()} {line}\n')
                self._file.flush()

    def _drain_buffer(self, buf: bytearray, flush_partial: bool = False) -> None:
        while (nl := buf.find(b'\n')) != -1:
            raw = bytes(buf[:nl]).rstrip(b'\r')
            del buf[:nl + 1]
            self._write_line(raw.decode('utf-8', errors='replace'))
        if flush_partial and buf:
            raw = bytes(buf).rstrip(b'\r')
            buf.clear()
            self._write_line(raw.decode('utf-8', errors='replace'))

    def _run(self) -> None:
        if termios is not None:
            self._run_posix()
        else:
            self._run_pyserial()

    def _try_open_posix(self) -> int | None:
        fd: int | None = None
        try:
            fd = os.open(self.port, os.O_RDONLY | os.O_NOCTTY | os.O_NONBLOCK)
            _configure_posix(fd, self.baud)
            return fd
        except OSError as err:
            if fd is not None:
                try:
                    os.close(fd)
                except OSError:
                    pass
            self._write_line(f'[eval] serial open deferred ({err}); retrying')
            return None

    def _run_posix(self) -> None:
        buf = bytearray()
        warned = self._initial_fd is None
        while not self._stop.is_set():
            fd: int | None = self._initial_fd
            self._initial_fd = None
            try:
                if fd is None:
                    fd = os.open(self.port, os.O_RDONLY | os.O_NOCTTY | os.O_NONBLOCK)
                    _configure_posix(fd, self.baud)
                if warned:
                    self._write_line(f'[eval] serial reconnected ({self.port})')
                    warned = False
                while not self._stop.is_set():
                    ready, _, _ = select.select([fd], [], [], READ_TIMEOUT_S)
                    if not ready:
                        continue
                    chunk = os.read(fd, READ_CHUNK_BYTES)
                    if not chunk:
                        raise EOFError('serial EOF')
                    buf.extend(chunk)
                    self._drain_buffer(buf)
            except (OSError, EOFError) as err:
                self._drain_buffer(buf, flush_partial=True)
                if not warned and not self._stop.is_set():
                    self._write_line(f'[eval] serial disconnected ({err}); reconnecting')
                    warned = True
            finally:
                if fd is not None:
                    try:
                        os.close(fd)
                    except OSError:
                        pass
            if not self._stop.is_set():
                self._stop.wait(RECONNECT_S)
        self._drain_buffer(buf, flush_partial=True)

    def _run_pyserial(self) -> None:  # pragma: no cover - Windows fallback
        try:
            import serial  # type: ignore
        except ImportError:
            self._write_line('[eval] pyserial is required for --serial on non-POSIX hosts')
            return
        buf = bytearray()
        warned = False
        while not self._stop.is_set():
            conn = None
            try:
                conn = serial.Serial()
                conn.port = self.port
                conn.baudrate = self.baud
                conn.timeout = READ_TIMEOUT_S
                conn.dtr = False
                conn.rts = False
                conn.open()
                if warned:
                    self._write_line(f'[eval] serial reconnected ({self.port})')
                    warned = False
                while not self._stop.is_set():
                    chunk = conn.read(READ_CHUNK_BYTES)
                    if chunk:
                        buf.extend(chunk)
                        self._drain_buffer(buf)
            except Exception as err:
                self._drain_buffer(buf, flush_partial=True)
                if not warned and not self._stop.is_set():
                    self._write_line(f'[eval] serial disconnected ({err}); reconnecting')
                    warned = True
            finally:
                if conn is not None:
                    try:
                        conn.close()
                    except Exception:
                        pass
            if not self._stop.is_set():
                self._stop.wait(RECONNECT_S)
        self._drain_buffer(buf, flush_partial=True)
