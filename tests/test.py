"""Runs a host build against a fake Discord. Usage: test.py BINARY DATADIR (built with API=STORE=http://127.0.0.1:18700, LIST=http://127.0.0.1:18700/covers.ini, IMAGES=http://img.test/, STEAM_CDN=STEAM_STORE=http://127.0.0.1:18700, PORT=18643, FAST)"""
import json, os, signal, socket, subprocess, sys, threading, time, urllib.error, urllib.parse, urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
BIN, DATA = sys.argv[1:3]
gets, log, st = [], [], dict(blocked=False, approve=False, deny=False, access="A1", refresh="R1", n=1, reject_ps5=False, limit=0, down=False)
class H(BaseHTTPRequestHandler):
    def log_message(self, *a): pass
    def do_HEAD(self): self.do_GET()
    def do_GET(self):
        gets.append(self.path); d = b""; c = 404
        if self.path in ("/store/api/chihiro/00_09_000/titlecontainer/%s_00/image" % x for x in ("US/en/999/PPSA01547", "JP/ja/999/PPSA00001", "GB/en/999/CUSA00002")): c = 200
        if self.path == "/en-gb/concept/77": c, d = 200, b'[{"role":"LOGO","type":"IMAGE","url":"http://img.test/logo.png"},{"role":"MASTER","type":"IMAGE","url":"http://img.test/ok.png"}]'
        if self.path == "/en-gb/concept/78": c, d = 200, b'[{"role":"MASTER","url":"http://evil.test/x.png"}]'
        if self.path == "/steam/apps/220/library_600x900.jpg": c = 200
        for i, u in (("330", "https://shared.akamai.steamstatic.com/a/330/header.jpg?t=1"), ("440", "https://steamstatic.com.evil.test/x.jpg")):
            if self.path == "/api/appdetails?appids=%s&filters=basic" % i: c, d = 200, json.dumps({i: {"success": True, "data": {"header_image": u}}}).encode()
        if self.path == "/covers.ini": c, d = 200, b"# x\nPPSA00080=https://img.test/list.png\n"
        elif st["blocked"]: self.connection.close(); return
        self.send_response(c); self.send_header("Content-Length", str(len(d))); self.end_headers()
        if self.command == "GET": self.wfile.write(d)
    def do_POST(self):
        b = self.rfile.read(int(self.headers.get("Content-Length", 0))).decode()
        def out(c, j=None, **h):
            d = json.dumps(j).encode() if j is not None else b""
            self.send_response(c); self.send_header("Content-Length", str(len(d)))
            for k, v in h.items(): self.send_header(k.replace("_", "-"), v)
            self.end_headers(); self.wfile.write(d)
        p = self.path; f = dict(urllib.parse.parse_qsl(b)) if "json" not in self.headers["Content-Type"] else json.loads(b)
        log.append((time.time(), p, f))
        if st["down"]: return out(500, {"message": "down"})
        if p == "/oauth2/device/authorize":
            assert f["scope"] == "sdk.social_layer_presence"
            return out(200, dict(device_code="DEV/1+", user_code="ABCD-EFGH", verification_uri_complete="https://discord.com/activate?user_code=ABCD-EFGH", expires_in=300, interval=5))
        if p == "/oauth2/token":
            if "device_code" in f:
                assert f["device_code"] == "DEV/1+"
                if st["deny"]: return out(400, {"error": "access_denied"})
                if not st["approve"]: return out(400, {"error": "authorization_pending"})
            elif f["refresh_token"] != st["refresh"]: return out(400, {"error": "invalid_grant"})
            st["n"] += 1; st["access"], st["refresh"] = "A%d" % st["n"], "R%d" % st["n"]
            return out(200, dict(access_token=st["access"], refresh_token=st["refresh"], expires_in=604800))
        if p == "/oauth2/token/revoke": return out(200, {})
        if self.headers.get("Authorization") != "Bearer " + st["access"]: return out(401, {"message": "401: Unauthorized"})
        if p.endswith("/delete"): return out(204)
        if st["limit"]: st["limit"] -= 1; return out(429, {"message": "slow"}, Retry_After="1")
        if st["reject_ps5"] and f["activities"][0]["platform"] == "ps5": return out(400, {"message": "bad platform"})
        return out(200, {"token": f.get("token") or "S%d" % len(log)})
srv = ThreadingHTTPServer(("127.0.0.1", 18700), H); threading.Thread(target=srv.serve_forever, daemon=True).start()
W = "http://127.0.0.1:18643"
def web(m, p, h=None, host=None):
    r = urllib.request.Request(W + p, method=m, headers=h or {})
    if host: r.add_header("Host", host)
    try:
        with urllib.request.urlopen(r, timeout=5) as x: return x.status, x.read().decode()
    except urllib.error.HTTPError as e: return e.code, ""
def post(p): return web("POST", p, {"X-Discord-Status": "1"})[0]
def state(): return json.loads(web("GET", "/api/state")[1])
def wait(c, what, t=15):
    e = time.time() + t
    while time.time() < e:
        try:
            if c(): print("ok  ", what); return
        except OSError: pass
        time.sleep(.2)
    print("FAIL", what, "\n", log[-4:]); p.kill(); sys.exit(1)
def check(c, what): wait(c if callable(c) else lambda: c, what, .1)
def game(t): open(DATA + "/fake_game", "w").write(t)
def posts(): return [x[2] for x in log if x[1].endswith("headless-sessions")]
def dels(): return [x[2]["token"] for x in log if x[1].endswith("/delete")]
def start(): return subprocess.Popen([BIN], stdout=subprocess.DEVNULL)
for t, c, i in (("PPSA01547", 0, "UP1"), ("PPSA00001", 0, "JP1"), ("PPSA00002", 65536, "EP1"), ("PPSA00077", 0, "UP1"), ("PPSA00078", 0, "EP1"), ("PPSA00079", 0, "UP1"), ("PPSA00080", 0, "UP1"), ("PPSA08560", 0, "UP1")):
    os.makedirs(f"{DATA}/appmeta/{t}", exist_ok=True)
    json.dump({"applicationCategoryType": c, "contentId": i, "conceptId": str(int(t[4:])), "localizedParameters": {"defaultLanguage": "en-US", "en-US": {"titleName": "Gäme™ \"%s\"" % t + ("ü" * 200 if t == "PPSA00001" else "")}}}, open(f"{DATA}/appmeta/{t}/param.json", "w"))
os.makedirs(DATA + "/appmeta/CUSA00001", exist_ok=True)
import struct
keys, val = b"TITLE\0", b"Old Game\0"
open(DATA + "/appmeta/CUSA00001/param.sfo", "wb").write(b"\0PSF" + struct.pack("<4I", 0x101, 36, 44, 1) + struct.pack("<HHIII", 0, 0x204, len(val), 16, 0) + keys.ljust(8, b"\0") + val)
open(DATA + "/covers.ini", "w").write("CUSA00001=https://example.com/a.png\n")
p = start()
wait(lambda: state()["state"] == "out", "starts signed out")
check("PS5 Discord Status" in web("GET", "/")[1], "page is served")
check(web("GET", "/", host="evil.example")[0] == 403, "foreign host name is refused")
check(web("POST", "/api/login")[0] == 404, "POST without the header is refused")
post("/api/login"); wait(lambda: state()["code"] == "ABCD-EFGH", "code is shown")
check(web("GET", "/qr.svg")[1].startswith("<svg"), "QR code is served"); open(DATA + "/qr.svg", "w").write(web("GET", "/qr.svg")[1])
st["deny"] = True; wait(lambda: "denied" in state()["err"], "denied sign-in is reported"); st["deny"] = False
post("/api/login"); wait(lambda: state()["state"] == "wait", "second try"); st["approve"] = True
wait(lambda: state()["state"] == "in", "signed in")
check(oct(os.stat(DATA + "/login.json").st_mode)[-3:] == "600", "login file is private")
check(not posts(), "nothing is shown without a game")
game("PPSA01547"); wait(lambda: state()["live"], "game is shown")
a = posts()[-1]["activities"][0]
check(a["name"] == 'Gäme™ "PPSA01547"' and a["platform"] == "ps5" and "/US/en/999/PPSA01547_00/" in a["assets"]["large_image"], "name, platform and cover")
check(abs(a["timestamps"]["start"] / 1000 - time.time()) < 15, "start time")
tok = json.dumps(posts()[-1]); n = len(posts()); wait(lambda: len(posts()) > n and posts()[-1].get("token"), "status is renewed with its token")
check(posts()[-1]["activities"][0]["timestamps"] == a["timestamps"], "renewal keeps the start time")
d = len(dels()); game("PPSA00001"); wait(lambda: posts()[-1]["activities"][0]["name"].endswith("ü"), "game change, long name is cut cleanly")
check(len(dels()) == d + 1, "old status was removed first"); check("/JP/ja/" in posts()[-1]["activities"][0]["assets"]["large_image"], "Japanese game uses the Japanese store")
game("PPSA00002"); wait(lambda: len(dels()) == d + 2, "media app hides the status")
st["reject_ps5"] = True; game("CUSA00001"); wait(lambda: posts()[-1]["activities"][0]["platform"] == "desktop", "falls back if ps5 is refused")
a = posts()[-1]["activities"][0]; check(a["name"] == "Old Game" and a["assets"]["large_image"] == "https://example.com/a.png", "PS4 name and own cover")
st["access"] = "changed"; n = st["n"]; wait(lambda: st["n"] == n + 1 and posts()[-1].get("token"), "expired access token is renewed")
d = len(dels()); game(""); wait(lambda: len(dels()) == d + 1, "status goes away with the game")
img = lambda: posts()[-1]["activities"][0]["assets"]["large_image"]
def cover(tid, what, c):
    n = len(posts()); game(tid); wait(lambda: len(posts()) > n and tid in posts()[-1]["activities"][0]["name"], "game " + tid); check(lambda: c(img()), what)
cover("PPSA00077", "cover from the store page", lambda u: u == "http://img.test/ok.png")
cover("PPSA00078", "foreign picture address is refused, neutral cover", lambda u: u.endswith("/assets/game.png"))
st["blocked"] = True; cover("PPSA00079", "store blocked: image service with fallback", lambda u: u.startswith("https://images.weserv.nl/") and "/GB/en/999/PPSA00079_00/" in u and u.endswith("/assets/game.png") and len(u) < 256); cover("PPSA08560", "store blocked: built-in list", lambda u: u.startswith("https://image.api.playstation.com/")); cover("PPSA00080", "store blocked: online list", lambda u: u == "https://img.test/list.png"); st["blocked"] = False
n = len(gets); cover("PPSA00077", "found cover is remembered", lambda u: u == "http://img.test/ok.png" and len(gets) == n)
def pc(tid, install, name, cat=0, launch=True):
    f = f"{DATA}/homebrew/{tid}"; os.makedirs(f + "/sce_sys", exist_ok=True)
    if name: json.dump({"applicationCategoryType": cat, "titleId": tid, "localizedParameters": {"en-US": {"titleName": name}}}, open(f + "/sce_sys/param.json", "w"))
    if launch: json.dump({"schema_version": 1, "app_id": 1, "title_id": tid, "install_id": install}, open(f + "/game-launch.json", "w"))
def play(tid, name, what, c):
    n = len(posts()); game(tid); wait(lambda: len(posts()) > n and posts()[-1]["activities"][0]["name"] == name, "Playden: " + name); check(lambda: c(img()), what)
neutral = lambda u: u.endswith("/assets/game.png") and "weserv" not in u
pc("FAKE78001", "steam-220", "Half-Life 2", 65536); pc("FAKE78002", "steam-330", "New Game"); pc("FAKE78003", "steam-440", "Odd Game"); pc("FAKE78004", "gog-1207658924", "GOG Game"); pc("FAKE78005", "steam-550", ""); pc("FAKE78006", "", "No Launch File", launch=False)
os.makedirs(DATA + "/appmeta/FAKE78001", exist_ok=True); json.dump({"localizedParameters": {"en-US": {"titleName": "Stale"}}}, open(DATA + "/appmeta/FAKE78001/param.json", "w"))
play("FAKE78001", "Half-Life 2", "Steam cover, whatever the title category", lambda u: u.endswith("/steam/apps/220/library_600x900.jpg"))
play("FAKE78002", "New Game", "cover from the Steam store", lambda u: u == "https://shared.akamai.steamstatic.com/a/330/header.jpg")
play("FAKE78003", "Odd Game", "foreign Steam picture address is refused", neutral)
play("FAKE78004", "GOG Game", "other store: neutral cover", neutral)
play("FAKE78005", "Steam game 550", "no picture on Steam: neutral cover", neutral)
play("FAKE78006", "No Launch File", "no launch file: name is still shown", neutral)
pc("FAKE78001", "steam-330", "Replaced"); play("FAKE78001", "Replaced", "reused title ID gets the new game's cover", lambda u: u.endswith("/a/330/header.jpg"))
open(DATA + "/covers.ini", "a").write("steam-660=https://example.com/own.png\n"); pc("FAKE78007", "steam-660", "Own Cover"); play("FAKE78007", "Own Cover", "own cover by Steam app ID", lambda u: u == "https://example.com/own.png")
st["blocked"] = True; pc("FAKE78008", "steam-770", "Blocked"); play("FAKE78008", "Blocked", "Steam blocked: image service with fallback", lambda u: u.startswith("https://images.weserv.nl/") and "/apps/770/" in u and len(u) < 256); st["blocked"] = False
d = len(dels()); game("FAKE77031"); wait(lambda: len(dels()) == d + 1, "Playden's own launcher is not shown as a game")
game("FAKE78001"); wait(lambda: state()["live"], "PC game again")
check(state()["live"], "shown again")
d = len(dels()); q = p; p = start(); wait(lambda: q.poll() is not None, "a new copy replaces the old one"); check(len(dels()) == d + 1, "old copy cleared its status")
wait(lambda: state()["live"], "still signed in after a restart")
p.kill(); p.wait(); d = len(dels()); p = start(); wait(lambda: state()["live"] and len(dels()) == d + 1, "leftover status is removed after a hard stop")
st["access"] = st["refresh"] = "gone"; wait(lambda: state()["state"] == "out" and state()["err"], "rejected login is dropped")
n = len(log); time.sleep(6); check(len(log) == n, "and is not sent again"); check(not os.path.exists(DATA + "/login.json"), "login file is gone")
post("/api/login"); wait(lambda: state()["live"], "sign in again")
d = len(dels()); post("/api/logout"); wait(lambda: state()["state"] == "out" and log[-1][1].endswith("revoke") and len(dels()) == d + 1, "log out clears and revokes")
p.send_signal(signal.SIGTERM); p.wait(5)
t = open(DATA + "/log.txt").read(); check(not any('"%s"' % x in t or " %s\n" % x in t for x in ("A2", "R2", "DEV/1+")), "no tokens in the log")
print("ALL OK")
