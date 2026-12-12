"""Serve one random in-memory fixture to a designated SF57 on the local LAN."""
import argparse
import ipaddress
import secrets
import time
import zlib
from http.server import BaseHTTPRequestHandler, HTTPServer


def lan_address(value):
    addr = ipaddress.IPv4Address(value)
    if not addr.is_private or addr.is_unspecified or addr.is_multicast:
        raise argparse.ArgumentTypeError("use the local LAN IPv4 address")
    return str(addr)


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bind", type=lan_address, help="Mac LAN address")
    parser.add_argument("board", type=lan_address, help="development board LAN address")
    parser.add_argument("--size", type=int, default=2*1024*1024+37, help="bytes, 1 to 16 MiB maximum")
    parser.add_argument("--count", type=int, default=4, help="number of successful responses")
    args = parser.parse_args()
    if not (1 <= args.size <= 16*1024*1024 and 1 <= args.count <= 20):
        parser.error("invalid size or count")
    blob = secrets.token_bytes(args.size)
    path = "/" + secrets.token_hex(5)
    checksum = zlib.crc32(blob)
    served = 0

    class SingleFile(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.0"

        def log_message(self, *args):
            pass

        def do_GET(self):
            nonlocal served
            if self.path != path:
                self.send_error(404)
                return
            self.send_response(200)
            self.send_header("Content-Length", str(len(blob)))
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Connection", "close")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(blob)
            served += 1
            print(time.strftime("%F %T"), f"sent={served} HTTP 200 bytes={len(blob)} "
                  f"crc32={checksum:08x}", flush=True)

    class Fixture(HTTPServer):
        def verify_request(self, request, peer):
            request.settimeout(30)
            return peer[0] == args.board

        def handle_error(self, request, peer):
            print("Incomplete HTTP transfer", flush=True)

    with Fixture((args.bind, 0), SingleFile) as server:
        url = f"http://{args.bind}:{server.server_address[1]}{path}"
        for command in ("net", "fetch"):
            line = f"tfctl {command} {url} {len(blob)} {checksum:08x}"
            if len(line) >= 79:
                raise ValueError("command would exceed NSH line length")
            print(line, flush=True)
        server.timeout = 1
        until = time.monotonic() + 300
        while served < args.count and time.monotonic() < until:
            server.handle_request()
    if served != args.count:
        raise SystemExit(f"Timed out after {served} successful requests")


if __name__ == "__main__":
    run()
