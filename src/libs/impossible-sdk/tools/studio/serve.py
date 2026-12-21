"""Studio's views as a page on 127.0.0.1: doctor, plan, needs and CI, read only.

The server binds the loopback address only, answers GET and nothing else, and runs a view when the page
asks for it. Stop it with Ctrl+C.
"""
import html
import json
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from common import StudioError, find_os

HOST = "127.0.0.1"
VIEWS = ("doctor", "plan", "needs", "ci")

PAGE = """<!doctype html>
<html lang="en"><head><meta charset="utf-8"><title>SDK Studio</title>
<style>
body{font:14px system-ui,sans-serif;margin:2rem;max-width:72rem;color:#1b1b1b;background:#f7f7f7}
nav button{font:inherit;margin-right:.5rem;padding:.4rem .9rem;border:1px solid #bbb;border-radius:4px;background:#fff}
nav button[aria-pressed=true]{background:#005fb8;color:#fff;border-color:#005fb8}
pre{background:#fff;border:1px solid #ddd;border-radius:4px;padding:1rem;white-space:pre-wrap}
</style></head><body>
<h1>SDK Studio</h1>
<p>Impossible SDK at __ROOT__. Read only: nothing here builds, commits or pushes.</p>
<nav>__BUTTONS__</nav>
<pre id="out">Choose a view.</pre>
<script>
async function show(view, button) {
  for (const b of document.querySelectorAll('nav button')) b.setAttribute('aria-pressed', b === button);
  const out = document.getElementById('out');
  out.textContent = 'Running ' + view + '...';
  const r = await fetch('/api/' + view);
  const body = await r.json();
  out.textContent = body.text || body.error;
}
</script></body></html>
"""


def render(view, os_path=None):
    """(text, data) of one view."""
    if view == "doctor":
        import doctor
        results = doctor.checks(os_path)
        return doctor.text(results), [dict(zip(("name", "state", "detail", "fix"), r)) for r in results]
    if view == "plan":
        import plan
        rep = plan.report()
        return plan.text(rep), rep
    if view == "needs":
        import needs
        rep = needs.report(find_os(os_path)[0])
        return needs.text(rep), rep
    if view == "ci":
        import ci
        rep = ci.report([("fork", ci.fork_repo()), ("upstream", ci.UPSTREAM)])
        return ci.text(rep), rep
    raise StudioError(f"no view {view}")


def handler(os_path=None, renderer=render, root="the SDK"):
    class Handler(BaseHTTPRequestHandler):
        def _send(self, code, body, kind):
            data = body.encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", kind)
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(data)

        def do_GET(self):  # noqa: N802 (the name http.server calls)
            if self.path in ("/", "/index.html"):
                buttons = "".join(f'<button onclick="show(\'{v}\', this)">{v}</button>' for v in VIEWS)
                page = PAGE.replace("__ROOT__", html.escape(str(root))).replace("__BUTTONS__", buttons)
                return self._send(200, page, "text/html; charset=utf-8")
            if self.path.startswith("/api/") and self.path[5:] in VIEWS:
                try:
                    text, data = renderer(self.path[5:], os_path)
                    return self._send(200, json.dumps({"text": text, "data": data}), "application/json")
                except StudioError as exc:
                    return self._send(200, json.dumps({"error": str(exc)}), "application/json")
            return self._send(404, json.dumps({"error": "not found"}), "application/json")

        def do_POST(self):  # noqa: N802
            self._send(405, json.dumps({"error": "read only"}), "application/json")

        do_PUT = do_DELETE = do_PATCH = do_POST

        def log_message(self, fmt, *args):
            pass

    return Handler


def make_server(port=0, os_path=None, renderer=render, root="the SDK"):
    return ThreadingHTTPServer((HOST, port), handler(os_path, renderer, root))


def serve(port=8765, os_path=None):
    from common import ROOT
    server = make_server(port, os_path, root=ROOT)
    print(f"studio serve: http://{HOST}:{server.server_address[1]}/ (Ctrl+C stops it)", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()
    return 0


def start_in_thread(server):
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    return thread
