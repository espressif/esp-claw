# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Local HTTP transport regression tests for the evaluation proxy."""
from http import HTTPStatus
from http.client import HTTPResponse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import socket
import threading
import unittest

from proxy import LlmProxy


class ProxyRequestTests(unittest.TestCase):
    def setUp(self):
        self.upstream_requests = []
        requests = self.upstream_requests

        class Provider(BaseHTTPRequestHandler):
            def do_POST(self):
                body = self.rfile.read(int(self.headers.get('Content-Length', '0')))
                requests.append(body)
                try:
                    data = json.loads(body)
                    rejected = data.get('model') == 'unsupported-model'
                except (ValueError, AttributeError):
                    rejected = True
                response = b'{"error":{"code":"upstream_rejection"}}' if rejected else b'{"ok":true}'
                self.send_response(HTTPStatus.BAD_REQUEST if rejected else HTTPStatus.OK)
                self.send_header('Content-Length', str(len(response)))
                self.end_headers()
                self.wfile.write(response)

            def log_message(self, *args):
                pass

        upstream = ThreadingHTTPServer(('127.0.0.1', 0), Provider)
        upstream_thread = threading.Thread(target=upstream.serve_forever, daemon=True)
        upstream_thread.start()
        self.addCleanup(upstream.server_close)
        self.addCleanup(upstream_thread.join)
        self.addCleanup(upstream.shutdown)
        self.proxy = LlmProxy(0, f'http://127.0.0.1:{upstream.server_port}')
        self.proxy.start()
        self.addCleanup(self.proxy.stop)

    def exchange(self, wire: bytes, *, end_request: bool = False):
        with socket.create_connection(('127.0.0.1', self.proxy.server.server_port), timeout=5) as conn:
            conn.sendall(wire)
            if end_request:
                conn.shutdown(socket.SHUT_WR)
            response = HTTPResponse(conn)
            response.begin()
            return response.status, json.loads(response.read())

    @staticmethod
    def request_line() -> bytes:
        return b'POST /chat/completions HTTP/1.1\r\nHost: localhost\r\n'

    @classmethod
    def framed_request(cls, body: bytes, *, declared: int | None = None) -> bytes:
        length = len(body) if declared is None else declared
        return cls.request_line() + f'Content-Length: {length}\r\n\r\n'.encode() + body

    def test_truncated_request_never_reaches_provider(self):
        cases = ((b'', HTTPStatus.LENGTH_REQUIRED, 'missing_content_length'),
                 (b'Content-Length: 64\r\n', HTTPStatus.REQUEST_TIMEOUT, 'incomplete_request_body'),
                 (b'Expect: 100-continue\r\n', HTTPStatus.LENGTH_REQUIRED, 'missing_content_length'))
        for suffix, expected_status, expected_code in cases:
            with self.subTest(suffix=suffix):
                status, body = self.exchange(self.request_line() + suffix, end_request=True)
                self.assertEqual(status, expected_status)
                self.assertEqual(body['error']['code'], expected_code)
        totals, calls = self.proxy.end_task(1)
        self.assertEqual(totals['request_errors'], 3)
        self.assertTrue(all(c.status is None for c in calls))
        self.assertEqual(self.upstream_requests, [])

    def test_short_body_records_lengths_and_leaves_fault_for_valid_request(self):
        self.proxy.begin_task([{'status': 503, 'count': 1}])
        body = b'{"messages":[{"role":"user","content":"hi"}]}'
        status, response = self.exchange(self.framed_request(body[:-1], declared=len(body)), end_request=True)
        self.assertEqual(status, HTTPStatus.REQUEST_TIMEOUT)
        self.assertEqual(response['error']['code'], 'incomplete_request_body')
        self.assertEqual(self.upstream_requests, [])

        status, _ = self.exchange(self.framed_request(body))
        self.assertEqual(status, HTTPStatus.SERVICE_UNAVAILABLE)
        self.assertEqual(self.upstream_requests, [])
        status, _ = self.exchange(self.framed_request(body))
        self.assertEqual(status, HTTPStatus.OK)
        self.assertEqual(self.upstream_requests, [body])

        totals, calls = self.proxy.end_task(1)
        incomplete = calls[0].summary()
        self.assertIsNone(incomplete['status'])
        self.assertEqual(incomplete['request_error_status'], HTTPStatus.REQUEST_TIMEOUT)
        self.assertEqual(incomplete['content_length'], len(body))
        self.assertEqual(incomplete['received_body_bytes'], len(body) - 1)
        self.assertEqual(totals['request_errors'], 1)
        self.assertEqual(totals['faults_injected'], 1)

    def test_invalid_json_stays_local_but_provider_rejection_is_forwarded(self):
        status, response = self.exchange(self.framed_request(b'{"messages":'))
        self.assertEqual(status, HTTPStatus.BAD_REQUEST)
        self.assertEqual(response['error']['code'], 'invalid_request_json')
        self.assertEqual(self.upstream_requests, [])

        body = b'{"model":"unsupported-model","messages":[{"role":"user","content":"hi"}]}'
        status, response = self.exchange(self.framed_request(body))
        self.assertEqual(status, HTTPStatus.BAD_REQUEST)
        self.assertEqual(response['error']['code'], 'upstream_rejection')
        self.assertEqual(self.upstream_requests, [body])

        totals, calls = self.proxy.end_task(1)
        self.assertEqual(totals['request_errors'], 1)
        self.assertIsNone(calls[0].status)
        self.assertEqual(calls[1].status, HTTPStatus.BAD_REQUEST)
        self.assertEqual(calls[1].request_error, '')


if __name__ == '__main__':
    unittest.main()
