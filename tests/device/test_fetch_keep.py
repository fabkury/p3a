# SPDX-License-Identifier: Apache-2.0
"""The connection kept between requests to one host (D115), on the device,
against a server on the workstation that counts its connections and can
close one behind the device's back.

The rules are host-tested (test_fetch_keep.c). Here: that the second
request really goes out on the first one's connection, that a connection
the server closed costs a GET nothing, that a POST is not repeated for
free, and that an idle connection is closed.
"""
import http.server
import socket
import threading
import time

import pytest

import lab

pytestmark = pytest.mark.live


class Server:
    """Speaks HTTP/1.1 and keeps connections open, as the real hosts do."""

    def __init__(self, device_ip: str):
        probe = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        probe.connect((device_ip, 80))
        ip = probe.getsockname()[0]  # this machine, as the device reaches it
        probe.close()
        self.connections = 0   # ever opened
        self.open = 0          # open now
        self.requests: list = []
        self.hang_up_after = False  # close after answering, without saying so
        server = self

        class Handler(http.server.BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def setup(self):
                super().setup()
                server.connections += 1
                server.open += 1

            def finish(self):
                server.open -= 1
                super().finish()

            def answer(self):
                length = int(self.headers.get("Content-Length") or 0)
                sent = self.rfile.read(length) if length else b""
                server.requests.append((self.command, self.path, sent))
                if self.headers.get("Host") != server.base[len("http://"):]:
                    # As a server of many names answers a request that names none of them
                    # (a kept connection once sent no "Host" from its second request on).
                    body, status = b"no such host", 404
                elif self.path.startswith("/missing"):
                    body, status = b"no such thing", 404
                else:
                    body, status = b"p3a keep test: " + self.path.encode() + b" " + sent, 200
                self.send_response(status)
                self.send_header("Content-Length", str(len(body)))
                if self.path.startswith("/close"):
                    self.send_header("Connection", "close")
                self.end_headers()
                self.wfile.write(body)
                if server.hang_up_after:
                    self.close_connection = True

            do_GET = answer   # noqa: N815
            do_POST = answer  # noqa: N815

            def log_message(self, *args):
                pass

        self.server = http.server.ThreadingHTTPServer(("0.0.0.0", 0), Handler)
        self.base = f"http://{ip}:{self.server.server_address[1]}"
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def close(self):
        self.server.shutdown()
        self.server.server_close()


@pytest.fixture()
def rig(bring_up):
    uart = bring_up[0]
    ip = lab.provision(uart)["ip"]
    # Nothing else may fetch meanwhile: a fetch to another host closes the kept connection.
    uart.command("sched activate", {"name": "", "channels": [{"source": "local"}]})
    # That goes for the look for a new firmware too, two minutes after the network is up: it fell
    # into the wait of the idle test once (2026-12-15).
    looks = uart.command("settings get")["update_auto_check"]
    uart.command("settings set", {"update_auto_check": False})
    server = Server(ip)
    yield uart, server
    server.close()
    uart.command("settings set", {"update_auto_check": looks})


def get(uart, server, path: str, **more) -> dict:
    return uart.command("fetch get", {"url": server.base + path, **more}, timeout=60)


def wait_closed(server, timeout: float) -> float:
    start = time.monotonic()
    while server.open > 0 and time.monotonic() - start < timeout:
        time.sleep(0.2)
    return time.monotonic() - start


def test_requests_to_one_host_share_a_connection(rig):
    uart, server = rig
    first = get(uart, server, "/a")
    assert first["result"] == "ok" and first["reused"] is False and "/a" in first["start"]
    for path in ("/b", "/c?x=1", "/d"):
        got = get(uart, server, path)
        assert got["result"] == "ok" and got["reused"] is True and got["attempts"] == 1
        assert path in got["start"], "the answer is this request's, not the one before's"
    assert server.connections == 1, "four requests, one connection"
    # A POST straight after may use it too (the pages of a Makapix listing do).
    posted = get(uart, server, "/rpc", post="page=2")
    assert posted["result"] == "ok" and posted["reused"] is True and "page=2" in posted["start"]
    assert server.connections == 1
    assert [r[0] for r in server.requests] == ["GET", "GET", "GET", "GET", "POST"]


def test_a_request_that_ended_badly_or_a_server_that_says_close_keeps_nothing(rig):
    uart, server = rig
    assert get(uart, server, "/a")["result"] == "ok"
    missing = get(uart, server, "/missing")
    assert missing["result"] == "MISSING" and missing["reused"] is True and missing["attempts"] == 1
    after = get(uart, server, "/b")
    assert after["result"] == "ok" and after["reused"] is False, "its body was not read: the connection went"
    closing = get(uart, server, "/close")
    assert closing["result"] == "ok" and closing["reused"] is True
    assert get(uart, server, "/c")["reused"] is False, "the server said it closes: nothing was kept"
    assert server.connections == 3


def test_a_connection_the_server_closed_costs_a_get_nothing(rig):
    uart, server = rig
    server.hang_up_after = True  # every answer is followed by a silent close
    first = get(uart, server, "/a")
    assert first["result"] == "ok" and first["reused"] is False
    wait_closed(server, 5)
    time.sleep(0.5)
    again = get(uart, server, "/b", attempts=1)
    assert again["result"] == "ok" and "/b" in again["start"], "made once more on a new connection"
    assert again["attempts"] == 1, "and that was not one of its attempts: it has only one"
    assert again["reused"] is False
    assert server.connections == 2
    assert [r[1] for r in server.requests] == ["/a", "/b"], "the server saw each request once"


def test_a_post_is_not_repeated_for_free(rig):
    uart, server = rig
    server.hang_up_after = True
    assert get(uart, server, "/a")["result"] == "ok"
    wait_closed(server, 5)
    time.sleep(0.5)
    # Within five seconds a POST takes the kept connection. The server has closed it: with one
    # attempt the request fails, as it would on any connection that broke, and is not sent twice.
    posted = get(uart, server, "/rpc", post="like=1", attempts=1)
    assert posted["result"] != "ok" and posted["reused"] is True and posted["attempts"] == 1
    assert [r[1] for r in server.requests] == ["/a"], "the server never saw it, and not twice either"
    # With attempts to spare, the next one opens a new connection.
    posted = get(uart, server, "/rpc", post="like=1", attempts=2)
    assert posted["result"] == "ok" and posted["reused"] is False
    assert [r[1] for r in server.requests] == ["/a", "/rpc"]


def test_a_post_does_not_use_a_connection_idle_for_five_seconds(rig):
    uart, server = rig
    assert get(uart, server, "/a")["result"] == "ok"
    time.sleep(6)
    posted = get(uart, server, "/rpc", post="x", attempts=1)
    assert posted["result"] == "ok" and posted["reused"] is False
    assert server.connections == 2


def test_an_idle_connection_is_closed_after_twenty_seconds(rig):
    uart, server = rig
    assert get(uart, server, "/a")["result"] == "ok"
    assert server.open == 1
    time.sleep(10)
    assert get(uart, server, "/b")["reused"] is True, "used within its time: kept on"
    assert server.open == 1
    took = wait_closed(server, 30)
    assert server.open == 0, "closed by the device, with no request to prompt it"
    assert 18 <= took <= 26, f"closed {took:.0f} s after its last use"
    assert get(uart, server, "/c")["reused"] is False


def test_another_host_closes_the_kept_connection(rig):
    uart, server = rig
    other = Server(lab.provision(uart)["ip"])
    try:
        assert get(uart, server, "/a")["result"] == "ok"
        assert get(uart, other, "/b")["reused"] is False
        assert wait_closed(server, 5) < 5 and server.open == 0, "one connection is kept, never two"
        assert other.open == 1
        assert get(uart, server, "/c")["reused"] is False
    finally:
        other.close()
