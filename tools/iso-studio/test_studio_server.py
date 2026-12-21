#!/usr/bin/env python3
"""Host tests for the ISO Studio web server (tools/iso-studio/studio.py):
only loopback Host names are served, so a DNS-rebinding page cannot read or
change the profile.

Run: python3 -m unittest discover -s tools/iso-studio -p 'test_*.py'
"""
from __future__ import annotations

import http.client
import os
import shutil
import sys
import tempfile
import threading
import unittest
from http.server import ThreadingHTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import studio  # noqa: E402


class HostCheckTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="iso-studio-srv-")
        self.srv = ThreadingHTTPServer(("127.0.0.1", 0), studio.make_handler(studio.Studio(self.tmp)))
        self.port = self.srv.server_address[1]
        self.t = threading.Thread(target=self.srv.serve_forever, daemon=True)
        self.t.start()

    def tearDown(self):
        self.srv.shutdown()
        self.srv.server_close()
        self.t.join(timeout=10)  # deadline: serve_forever returns after shutdown()
        shutil.rmtree(self.tmp, ignore_errors=True)

    def request(self, method: str, host: str, origin: str | None = None) -> int:
        c = http.client.HTTPConnection("127.0.0.1", self.port, timeout=10)  # deadline: 10 s per test request
        try:
            headers = {"Host": host}
            if origin is not None:
                headers["Origin"] = origin
            body = b"{}" if method == "PUT" else None
            if body is not None:
                headers["Content-Type"] = "application/json"
            c.request(method, "/api/profile", body=body, headers=headers)
            return c.getresponse().status
        finally:
            c.close()

    def test_loopback_names_are_served(self):
        for host in (f"127.0.0.1:{self.port}", f"localhost:{self.port}"):
            self.assertEqual(self.request("GET", host), 200, host)

    def test_rebound_name_is_refused_for_reads(self):
        self.assertEqual(self.request("GET", f"evil.example:{self.port}"), 403)

    def test_rebound_name_is_refused_for_writes_even_with_matching_origin(self):
        host = f"evil.example:{self.port}"
        self.assertEqual(self.request("PUT", host, origin=f"http://{host}"), 403)

    def test_cross_origin_write_is_still_refused(self):
        self.assertEqual(self.request("PUT", f"127.0.0.1:{self.port}", origin="http://evil.example"), 403)


if __name__ == "__main__":
    unittest.main()
