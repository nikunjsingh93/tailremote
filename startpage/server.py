"""One page with a button for every TailRemote device on the network.

Devices announce themselves (mDNS, _tailremote._tcp), so the list fills itself. This server only links to them:
the browser connects to a device directly, and access codes are never seen or stored here.
"""
import fcntl
import http.client
import ipaddress
import json
import os
import re
import secrets
import socket
import ssl
import struct
import sys
import threading
import time
from concurrent.futures import ThreadPoolExecutor
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlsplit

PORT = int(os.environ.get("PORT", "7440"))
DATA = Path(os.environ.get("DATA_DIR", "/data")) / "devices.json"
WEB = Path(__file__).parent / "web"
SERVICE = "_tailremote._tcp.local"
KINDS = ("computer", "laptop", "phone", "tablet")
MAX_DEVICES = 100
HOST_NAME = re.compile(r"^(?=.{1,253}$)[a-z0-9]([a-z0-9-]*[a-z0-9])?(\.[a-z0-9]([a-z0-9-]*[a-z0-9])?)*$", re.I)


# ---- addresses ----

def valid_host(host):
    if not isinstance(host, str):
        return False
    try:
        return ipaddress.ip_address(host).version == 4
    except ValueError:
        return bool(HOST_NAME.match(host))


def parse_address(text):
    """'192.168.1.5', 'pc.local:7444' or a whole link, to (scheme, host, port). None when it is not one."""
    text = str(text).strip()
    try:
        parts = urlsplit(text if "://" in text else "http://" + text)
        port = parts.port
    except ValueError:
        return None
    if parts.scheme not in ("http", "https") or not valid_host(parts.hostname) or parts.username:
        return None
    return parts.scheme, parts.hostname, port or (443 if parts.scheme == "https" else 7444)


def link(scheme, host, port):
    return f"{scheme}://{host}/" if (scheme, port) in (("http", 80), ("https", 443)) else f"{scheme}://{host}:{port}/"


# ---- mDNS ----

def encode_name(name):
    return b"".join(bytes([len(p)]) + p for p in (x.encode() for x in name.split("."))) + b"\0"


def read_name(data, pos):
    labels, end, jumps = [], None, 0
    while True:
        size = data[pos]
        if size >= 0xC0:
            end = end or pos + 2
            pos = (size & 0x3F) << 8 | data[pos + 1]
            jumps += 1
            if jumps > 10:
                raise ValueError("name loops")
        elif size == 0:
            return labels, end or pos + 1
        else:
            labels.append(data[pos + 1:pos + 1 + size].decode("utf-8", "replace"))
            pos += 1 + size


def parse_reply(data):
    """The TailRemote devices described in one mDNS answer."""
    questions, *counts = struct.unpack("!4H", data[4:12])
    pos = 12
    for _ in range(questions):
        pos = read_name(data, pos)[1] + 4
    found, targets = {}, {}
    for _ in range(sum(counts)):
        labels, pos = read_name(data, pos)
        kind, _, _, size = struct.unpack("!HHIH", data[pos:pos + 10])
        pos += 10
        value, end = data[pos:pos + size], pos + size
        if ".".join(labels[1:]).lower() == SERVICE:
            if kind == 33:
                targets[labels[0]] = ".".join(read_name(data, pos + 6)[0])
            elif kind == 16:
                fields, at = {}, 0
                while at < len(value):
                    key, _, text = value[at + 1:at + 1 + value[at]].decode("utf-8", "replace").partition("=")
                    fields[key] = text
                    at += 1 + value[at]
                found[labels[0]] = fields
        pos = end
    devices = []
    for instance, f in found.items():
        address = parse_address(f["url"]) if f.get("url") else \
            parse_address(f"{f.get('scheme', 'http')}://{f.get('host', '')}:{f.get('port', 7444)}")
        if address:
            local = targets.get(instance, "")
            devices.append({"key": instance.lower(), "name": (f.get("name") or instance)[:60], "address": address,
                            "local": local if valid_host(local) and local.endswith(".local") else ""})
    return devices


def lan_addresses():
    """This computer's addresses on real networks, not on Docker's or a VPN's."""
    wanted = os.environ.get("INTERFACES", "").split()
    out = []
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        for _, name in socket.if_nameindex():
            if name not in wanted if wanted else not name.startswith(("en", "eth", "wl")):
                continue
            try:
                out.append(socket.inet_ntoa(fcntl.ioctl(s, 0x8915, struct.pack("256s", name.encode()[:15]))[20:24]))
            except OSError:
                pass  # has no address now
    return out


def ask_network(seconds=1.5):
    query = struct.pack("!6H", 0, 0, 1, 0, 0, 0) + encode_name(SERVICE) + struct.pack("!2H", 12, 0x8001)
    socks = []
    for address in lan_addresses():
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF, socket.inet_aton(address))
            s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 255)
            s.bind((address, 0))
            s.settimeout(0.1)
            socks.append(s)
        except OSError:
            s.close()
    found = {}
    start = time.monotonic()
    asked = 0
    try:
        while time.monotonic() - start < seconds:
            if asked < 2 and time.monotonic() - start >= asked * 0.6:  # Wi-Fi may drop one
                asked += 1
                for s in socks:
                    try:
                        s.sendto(query, ("224.0.0.251", 5353))
                    except OSError:
                        pass
            for s in socks:
                try:
                    for d in parse_reply(s.recv(9000)):
                        found[d["key"]] = d
                except (OSError, ValueError, IndexError, struct.error):
                    pass
            if not socks:
                time.sleep(0.2)
    finally:
        for s in socks:
            s.close()
    return list(found.values())


# ---- is it on? ----

def answers(scheme, host, port, timeout=2.5):
    """Whether TailRemote is there. Its page can be read without a code."""
    try:
        if scheme == "https":
            c = http.client.HTTPSConnection(host, port, timeout=timeout, context=ssl.create_default_context())
        else:
            c = http.client.HTTPConnection(host, port, timeout=timeout)
        try:
            c.request("GET", "/", headers={"User-Agent": "tailremote-startpage"})
            r = c.getresponse()
            return r.status == 200 and b"TailRemote" in r.read(16384)
        finally:
            c.close()
    except (OSError, http.client.HTTPException, ValueError):
        return False


def guess_kind(name):
    if re.search(r"tab(let)?\b|ipad|\btab", name, re.I):
        return "tablet"
    if re.search(r"phone|pixel|moto|galaxy|oneplus|redmi|\bs\d{1,2}\b|\bsm-", name, re.I):
        return "phone"
    if re.search(r"laptop|book|thinkpad|dell|\bxps", name, re.I):
        return "laptop"
    return "computer"


# ---- the list ----

class Devices:
    def __init__(self, path):
        self.path = path
        self.lock = threading.RLock()
        self.online = {}
        self.items = []
        if path.exists():
            self.items = json.loads(path.read_text("utf-8"))["devices"]

    def save(self):
        self.path.parent.mkdir(parents=True, exist_ok=True)
        temp = self.path.with_suffix(".tmp")
        temp.write_text(json.dumps({"devices": self.items}, indent=1, ensure_ascii=False), "utf-8")
        temp.replace(self.path)

    def find(self, id_):
        return next((d for d in self.items if d["id"] == id_), None)

    def _add(self, name, address, **extra):
        scheme, host, port = address
        d = {"id": secrets.token_hex(4), "name": name, "kind": guess_kind(name), "scheme": scheme, "host": host,
             "port": port, "local": "", "key": "", "hidden": False, **extra}
        self.items.append(d)
        return d

    def merge(self, found):
        """Adds what announced itself. Returns the ids that are certainly on."""
        with self.lock:
            before = json.dumps(self.items)
            for f in found:
                scheme, host, port = f["address"]
                d = next((x for x in self.items if x["key"] == f["key"]), None) or \
                    next((x for x in self.items if not x["key"] and (x["host"], x["port"]) == (host, port)), None)
                if d is None:
                    if len(self.items) < MAX_DEVICES:
                        self._add(f["name"], f["address"], key=f["key"], local=f["local"])
                    continue
                d["key"] = f["key"]
                if (d["scheme"], d["host"], d["port"]) != (scheme, host, port):
                    # Only follow a move once the old address is dead. Otherwise anything on the network could
                    # take a device's name and be handed its access code.
                    if self.online.get(d["id"], True):
                        continue
                    d.update(scheme=scheme, host=host, port=port)
                d["local"] = f["local"]
            if json.dumps(self.items) != before:
                self.save()

    def check(self, pool):
        with self.lock:
            targets = [(d["id"], d["scheme"], d["host"], d["port"]) for d in self.items if not d["hidden"]]
        results = pool.map(lambda t: (t[0], answers(*t[1:])), targets)
        self.online = dict(results)

    def add(self, text, name):
        address = parse_address(text)
        if not address:
            raise ValueError("That is not an address. Try 192.168.1.20 or my-pc.local")
        with self.lock:
            old = next((d for d in self.items if (d["host"], d["port"]) == address[1:]), None)
            if old:
                old["hidden"] = False
            elif len(self.items) >= MAX_DEVICES:
                raise ValueError("The list is full.")
            else:
                self._add(clean_name(name) or address[1], address)
            self.save()

    def change(self, id_, body):
        with self.lock:
            d = self.find(id_)
            if not d:
                raise LookupError
            if clean_name(body.get("name")):
                d["name"] = clean_name(body["name"])
            if body.get("kind") in KINDS:
                d["kind"] = body["kind"]
            if isinstance(body.get("hidden"), bool):
                if body["hidden"] and not d["key"]:
                    self.items.remove(d)  # added by hand, so it will not come back by itself
                else:
                    d["hidden"] = body["hidden"]
            self.save()

    def order(self, ids):
        with self.lock:
            place = {id_: n for n, id_ in enumerate(ids) if isinstance(id_, str)}
            self.items.sort(key=lambda d: place.get(d["id"], len(place)))
            self.save()

    def public(self):
        with self.lock:
            return [{"id": d["id"], "name": d["name"], "kind": d["kind"], "hidden": d["hidden"],
                     "online": self.online.get(d["id"]), "address": d["host"],
                     "url": link(d["scheme"], d["host"], d["port"]),
                     # https certificates are for one name only
                     "localUrl": link("http", d["local"], d["port"]) if d["local"] and d["scheme"] == "http" else ""}
                    for d in self.items]


def clean_name(name):
    return " ".join(str(name or "").split())[:60]


class Watcher(threading.Thread):
    """Looks often while the page is open, and rarely when nobody is looking."""

    def __init__(self, devices):
        super().__init__(daemon=True)
        self.devices = devices
        self.wanted = threading.Event()
        self.last_visit = 0.0

    def visited(self):
        idle = time.monotonic() - self.last_visit > 30
        self.last_visit = time.monotonic()
        if idle:
            self.wanted.set()

    def run(self):
        with ThreadPoolExecutor(8) as pool:
            while True:
                self.wanted.clear()
                try:
                    self.devices.check(pool)
                    self.devices.merge(ask_network())
                    self.devices.check(pool)
                except Exception as e:  # keep looking whatever happens
                    print("Looking for devices failed:", repr(e), file=sys.stderr, flush=True)
                self.wanted.wait(8 if time.monotonic() - self.last_visit < 60 else 600)


# ---- the web server ----

TYPES = {".html": "text/html; charset=utf-8", ".js": "text/javascript; charset=utf-8",
         ".css": "text/css; charset=utf-8", ".svg": "image/svg+xml", ".png": "image/png", ".webmanifest": "application/manifest+json"}


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    timeout = 20
    server_version = "startpage"
    sys_version = ""

    def reply(self, status, body, kind="application/json"):
        data = body if isinstance(body, bytes) else json.dumps(body).encode()
        self.send_response(status)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-cache")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Referrer-Policy", "no-referrer")
        self.send_header("Content-Security-Policy",
                         "default-src 'self'; frame-ancestors 'none'; base-uri 'none'; form-action 'none'")
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(data)

    def do_GET(self):
        path = self.path.split("?")[0]
        if path == "/api/devices":
            self.server.watcher.visited()
            return self.reply(200, {"devices": self.server.devices.public()})
        if path == "/healthz":
            return self.reply(200, {"ok": True})
        file = {f"/{f.name}": f for f in WEB.iterdir()}.get("/index.html" if path == "/" else path)
        if not file:
            return self.reply(404, {"error": "Not found"})
        self.reply(200, file.read_bytes(), TYPES.get(file.suffix, "application/octet-stream"))

    do_HEAD = do_GET

    def do_POST(self):
        try:
            size = int(self.headers.get("Content-Length", ""))
        except ValueError:
            size = -1
        if not 0 <= size <= 16384:
            self.close_connection = True
            return self.reply(413, {"error": "Too large"})
        raw = self.rfile.read(size)
        # Only this page may change the list, not another website open in the same browser.
        origin = urlsplit(self.headers.get("Origin") or "").netloc
        if origin != self.headers.get("Host") or self.headers.get_content_type() != "application/json":
            return self.reply(403, {"error": "Not allowed"})
        devices = self.server.devices
        try:
            body = json.loads(raw)
            if not isinstance(body, dict):
                raise ValueError("Bad request")
            if self.path == "/api/devices":
                devices.add(body.get("address", ""), body.get("name"))
                self.server.watcher.wanted.set()
            elif self.path == "/api/order" and isinstance(body.get("ids"), list):
                devices.order(body["ids"])
            elif self.path.startswith("/api/devices/"):
                devices.change(self.path.rsplit("/", 1)[1], body)
            else:
                return self.reply(404, {"error": "Not found"})
        except LookupError:
            return self.reply(404, {"error": "That device is gone."})
        except ValueError as e:
            return self.reply(400, {"error": "Bad request" if isinstance(e, json.JSONDecodeError) else str(e)})
        self.reply(200, {"devices": devices.public()})

    def log_message(self, *args):
        pass


class Server(ThreadingHTTPServer):
    daemon_threads = True

    def handle_error(self, request, client_address):
        if not isinstance(sys.exc_info()[1], OSError):  # a browser that went away is not news
            super().handle_error(request, client_address)


def main():
    server = Server(("", PORT), Handler)
    server.devices = Devices(DATA)
    server.watcher = Watcher(server.devices)
    server.watcher.start()
    print(f"Start page on port {PORT}", flush=True)
    server.serve_forever()


if __name__ == "__main__":
    main()
