"""python3 test_server.py, on Linux"""
import http.client, json, struct, tempfile, threading, unittest
from pathlib import Path
import server as s


def reply(name="PC", ip="192.168.1.20", url=None, target="pc.local"):
    inst = s.encode_name(f"{name}.{s.SERVICE}")
    txt = [f"name={name}", "os=Linux"] + ([f"url={url}"] if url else [f"host={ip}", "port=7444", "scheme=http"])
    txt = b"".join(bytes([len(t.encode())]) + t.encode() for t in txt)
    rr = lambda n, t, v: n + struct.pack("!HHIH", t, 1, 10, len(v)) + v
    return struct.pack("!6H", 0, 0x8400, 0, 1, 0, 2) + rr(s.encode_name(s.SERVICE), 12, inst) + \
        rr(inst, 33, struct.pack("!3H", 0, 0, 7444) + s.encode_name(target)) + rr(inst, 16, txt)


class Test(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.file = Path(self.dir.name) / "devices.json"
        self.d = s.Devices(self.file)

    def test_reply(self):
        self.assertEqual(s.parse_reply(reply()), [{"key": "pc", "name": "PC", "address": ("http", "192.168.1.20", 7444), "local": "pc.local"}])
        self.assertEqual(s.parse_reply(reply(url="https://pc.tail.ts.net"))[0]["address"], ("https", "pc.tail.ts.net", 443))

    def test_bad_replies(self):
        self.assertEqual(s.parse_reply(reply(url="javascript:alert(1)")), [])
        self.assertEqual(s.parse_reply(reply(ip='x" onclick="')), [])
        good = reply()
        for n in range(len(good)):
            try:
                s.parse_reply(good[:n])
            except (ValueError, IndexError, struct.error):
                pass
        with self.assertRaises(ValueError):
            s.read_name(b"\xc0\x00", 0)

    def test_addresses(self):
        self.assertEqual(s.parse_address("my-pc.local"), ("http", "my-pc.local", 7444))
        self.assertEqual(s.parse_address("http://10.0.0.2:80/x?token=ABC"), ("http", "10.0.0.2", 80))
        for bad in ("", "a b", "ftp://x", "http://u:p@x", "x:99999", "-x", "<b>"):
            self.assertIsNone(s.parse_address(bad), bad)

    def test_kinds(self):
        for name, kind in {"Pixel 4a": "phone", "nik-s26-ultra": "phone", "moto x4": "phone", "Galaxy Tab S9": "tablet",
                           "ThinkPad P1": "laptop", "server": "computer", "Desktop": "computer"}.items():
            self.assertEqual(s.guess_kind(name), kind, name)

    def test_remembers_and_does_not_double(self):
        self.d.merge(s.parse_reply(reply()))
        self.d.merge(s.parse_reply(reply()))
        self.d.change(self.d.items[0]["id"], {"name": " My  PC ", "kind": "laptop"})
        self.d.merge(s.parse_reply(reply()))
        again = s.Devices(self.file).public()
        self.assertEqual([(x["name"], x["kind"]) for x in again], [("My PC", "laptop")])

    def test_address_follows_only_when_old_one_is_dead(self):
        self.d.merge(s.parse_reply(reply()))
        id_ = self.d.items[0]["id"]
        moved = s.parse_reply(reply(ip="192.168.1.66"))
        for online, host in ((None, "192.168.1.20"), (True, "192.168.1.20"), (False, "192.168.1.66")):
            self.d.online = {} if online is None else {id_: online}
            self.d.merge(moved)
            self.assertEqual(self.d.items[0]["host"], host)

    def test_hide_and_remove(self):
        self.d.merge(s.parse_reply(reply()))
        self.d.add("10.0.0.9", "Hand")
        found, hand = [x["id"] for x in self.d.items]
        self.d.change(found, {"hidden": True})
        self.d.change(hand, {"hidden": True})
        self.d.merge(s.parse_reply(reply()))
        self.assertEqual([(x["id"], x["hidden"]) for x in self.d.items], [(found, True)])

    def test_http(self):
        srv = s.Server(("127.0.0.1", 0), s.Handler)
        srv.devices, srv.watcher = self.d, s.Watcher(self.d)
        threading.Thread(target=srv.serve_forever, daemon=True).start()
        self.addCleanup(srv.server_close)
        self.addCleanup(srv.shutdown)
        host = "127.0.0.1:%d" % srv.server_port

        def ask(method, path, body=None, **headers):
            c = http.client.HTTPConnection(host, timeout=5)
            c.request(method, path, body, headers)
            r = c.getresponse()
            data = r.read()
            c.close()
            return r.status, data

        self.assertIn(b"My devices", ask("GET", "/")[1])
        for path in ("/../server.py", "/%2e%2e/server.py", "/server.py", "/devices.json", "/.."):
            self.assertEqual(ask("GET", path)[0], 404, path)
        ok = {"Content-Type": "application/json", "Origin": "http://" + host}
        body = json.dumps({"address": "10.0.0.9", "name": "x"})
        self.assertEqual(ask("POST", "/api/devices", body, **{**ok, "Origin": "http://evil.example"})[0], 403)
        self.assertEqual(ask("POST", "/api/devices", body, **{"Content-Type": "application/json"})[0], 403)
        self.assertEqual(ask("POST", "/api/devices", body, **{**ok, "Content-Type": "text/plain"})[0], 403)
        self.assertEqual(ask("POST", "/api/devices", "{", **ok)[0], 400)
        self.assertEqual(ask("POST", "/api/devices", json.dumps({"address": "a b"}), **ok)[0], 400)
        self.assertEqual(ask("POST", "/api/devices", "x" * 20000, **ok)[0], 413)
        self.assertEqual(ask("POST", "/api/devices", body, **ok)[0], 200)
        ids = [x["id"] for x in json.loads(ask("GET", "/api/devices")[1])["devices"]]
        self.assertEqual(ask("POST", "/api/order", json.dumps({"ids": [None, {}, ids[0]]}), **ok)[0], 200)
        self.assertEqual(ask("POST", "/api/devices/none", "{}", **ok)[0], 404)


unittest.main()
