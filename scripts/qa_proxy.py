"""Egress for the isolated pkgcheck worker. No registry or snapshot mounts."""
import ipaddress
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import re
import select
import socket
import threading
import time
from urllib.parse import urlsplit


def public_address(address):
    ip = ipaddress.ip_address(address)
    # Use IPv4 only to avoid translation and tunnel destinations.
    return ip.version == 4 and ip.is_global and not ip.is_multicast and not ip.is_reserved


def destination(target, tunnel):
    url = urlsplit("//" + target if tunnel else target)
    if url.username is not None or not url.hostname or url.fragment:
        raise ValueError
    if tunnel:
        if url.port != 443 or url.path or url.query:
            raise ValueError
    elif url.scheme != "http" or url.port not in (None, 80):
        raise ValueError
    if not re.fullmatch(r"[a-z0-9._-]+", url.hostname):
        raise ValueError
    return url.hostname, 443 if tunnel else 80, (url.path or "/") + ("?" + url.query if url.query else "")


class Proxy(BaseHTTPRequestHandler):
    lock = threading.Lock()
    next_connection = {}

    def log_message(self, *_):
        pass  # URLs can contain credentials.

    def setup(self):
        super().setup()
        self.connection.settimeout(12)

    def forward(self, tunnel):
        self.close_connection = True
        try:
            host, port, path = destination(self.path, tunnel)
            addresses = socket.getaddrinfo(host, port, socket.AF_INET, socket.SOCK_STREAM)
            if not addresses or not all(public_address(item[4][0]) for item in addresses):
                raise ValueError
            # Connect to the checked numeric address. Never resolve a second time.
            addr = addresses[0][4]
            with self.lock:
                now = time.monotonic()
                start = max(now, self.next_connection.get(host, 0), self.next_connection.get(addr[0], 0))
                if start - now > 4:
                    self.send_error(429)
                    return
                self.next_connection[host] = self.next_connection[addr[0]] = start + 1
            time.sleep(start - now)
            upstream = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            upstream.settimeout(8)
            try:
                upstream.connect(addr)
            except OSError:
                upstream.close()
                raise
        except ValueError:
            self.send_error(403)
            return
        except OSError:
            self.send_error(503)
            return
        with upstream:
            try:
                if tunnel:
                    self.send_response_only(200)
                    self.end_headers()
                else:
                    # Reconstruct one bodyless request and discard cookies and credentials.
                    upstream.sendall(f"{self.command} {path} HTTP/1.1\r\nHost: {host}\r\n"
                                     "User-Agent: gpo-pkgcheck\r\nConnection: close\r\n\r\n".encode("ascii"))
                streams = [upstream, self.connection] if tunnel else [upstream]
                deadline = time.monotonic() + 30
                remaining = 4 * 1024 * 1024
                while remaining > 0 and time.monotonic() < deadline:
                    ready, _, _ = select.select(streams, [], [], 10)
                    if not ready:
                        break
                    for src in ready:
                        chunk = src.recv(16384)
                        if not chunk:
                            return
                        remaining -= len(chunk)
                        (self.connection if src is upstream else upstream).sendall(chunk)
            except (OSError, UnicodeError):
                return

    def do_CONNECT(self):
        self.forward(True)

    def do_GET(self):
        self.forward(False)

    do_HEAD = do_GET


if __name__ == "__main__":
    ThreadingHTTPServer(("0.0.0.0", 8081), Proxy).serve_forever()
