"""Real Chrome against the device's HTTPS code (src/tls_proxy.cpp) and phone page.

http page -> "Use phone GPS" -> secure page -> certificate warning -> live phone
position -> route -> upload over TLS -> automatic re-route -> page reload.
A small server below stands in for the ESP32 WebServer (one client at a time,
closes every connection); map and route services are faked.
Needs: g++, libmbedtls-dev, pip playwright, Google Chrome.
"""
import glob, gzip, json, os, re, socket, subprocess, threading, time, urllib.parse
from playwright.sync_api import sync_playwright

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
HTTP, HTTPS = 18080, 18443
PAGE = gzip.compress(open(ROOT + "/web/index.html", "rb").read()
                     .replace(b"`https://${host}/?gps=1`", b"`https://${host}:%d/?gps=1`" % HTTPS))
fixes, uploads, state = [], [], {"off": False, "route": None}


def status():
    ph = bool(fixes) and time.time() - fixes[-1][0] < 10
    f = fixes[-1][1] if fixes else {}
    nav = {"route": False}
    if state["route"]:
        nav = {"route": True, "id": state["route"], "dest": "Test", "dlat": 28.62, "dlng": 77.23, "total": 950, "profile": "car",
               "snap": True, "rem": 700, "eta": 100, "prog": 1, "off": state["off"], "arr": False, "dist": 3}
    return {"fw": "test", "up": 1, "heap": 90000, "bat": -1, "nav": nav, "trip": {"dist": 0, "mov": 0, "max": 0},
            "gps": {"fix": ph, "phone": ph, "lat": float(f.get("lat", 0)), "lng": float(f.get("lon", 0)), "spd": float(f.get("spd", 0)) * 3.6,
                    "crs": 0, "crsOk": False, "alt": 0, "hdop": 1, "sats": 0, "view": 0, "chars": 0, "baud": 0, "hz": 1, "diag": 0,
                    "acc": round(float(f.get("acc", 0)))},
            "ui": {"view": 0, "zoom": 0, "theme": 1, "tz": 330}, "net": {"https": True, "mode": 1, "ssid": "x", "ip": "bikegps.test", "rssi": -50, "msg": ""}}


def handle(c):
    f = c.makefile("rb")
    line = f.readline().decode()
    if not line: return
    method, path, _ = line.split()
    h = {}
    while (l := f.readline()) != b"\r\n": k, v = l.decode().split(":", 1); h[k.lower()] = v.strip()
    body = f.read(int(h.get("content-length", 0)))
    p = path.split("?")[0]
    def send(b, ctype="application/json", extra=""):
        c.sendall(f"HTTP/1.1 200 OK\r\nContent-Type: {ctype}\r\n{extra}Content-Length: {len(b)}\r\nConnection: close\r\n\r\n".encode() + b)
    if p == "/": send(PAGE, "text/html", "Content-Encoding: gzip\r\n")
    elif p == "/api/status": send(json.dumps(status()).encode())
    elif p == "/api/trail":
        c.sendall(b"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n")
        for s in (b"[", b"[28.6,77.2]", b",[28.7,77.2]" * 300, b"]", b""): c.sendall(b"%x\r\n%s\r\n" % (len(s), s))
    elif p == "/api/gps":
        q = dict(urllib.parse.parse_qsl(body.decode()))
        if "src" not in q: fixes.append((time.time(), q))
        send(b'{"ok":true}')
    elif p == "/api/route/part":
        q = dict(urllib.parse.parse_qsl(path.split("?")[1]))
        if q["off"] == "0": state["tmp"] = b""
        assert len(state["tmp"]) == int(q["off"])
        state["tmp"] += body
        if "last" not in q: return send(b'{"ok":true}')
        uploads.append(state["tmp"]); state.update(route=len(uploads), off=False)
        send(b'{"ok":true,"id":%d,"roads":7}' % len(uploads))
    elif p == "/api/wifi": send(b'{"saved":[],"ssid":"x","connected":true}')
    else: send(b'{"ok":true}')
    c.settimeout(2)                       # WebServer waits for the client to close
    try: c.recv(1)
    except OSError: pass


def device():
    s = socket.socket(); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("127.0.0.1", HTTP)); s.listen(8)
    while True:
        c, _ = s.accept()
        try: handle(c)
        except Exception as e: print("device:", e)
        c.close()


route = {"code": "Ok", "routes": [{"distance": 950, "duration": 140,
    "geometry": {"coordinates": [[77.2295, 28.6129], [77.2295, 28.617], [77.23, 28.617], [77.23, 28.62]]},
    "legs": [{"steps": [{"name": "A", "maneuver": {"type": "depart", "location": [77.2295, 28.6129]}},
                        {"name": "", "maneuver": {"type": "arrive", "location": [77.23, 28.62]}}]}]}]}
# many wiggly streets: a large upload
ways = [{"type": "way", "tags": {"highway": "residential"}, "geometry": [
    {"lat": 28.611 + i * 0.0002 + (k % 2) * 0.0001, "lon": 77.227 + k * 0.0002} for k in range(60)]} for i in range(50)]


def fake(r):
    u = r.request.url
    if "bikegps.test" in u: return r.continue_()
    lf = os.environ.get("LEAFLET_DIST")        # optional: npm i leaflet, to see the map
    if lf and "leaflet" in u: return r.fulfill(path=lf + "/" + re.sub(r"\.min\.", ".", u.split("/")[-1]))
    if "routed-" in u or "project-osrm" in u: return r.fulfill(json=route)
    if "overpass" in u or "interpreter" in u: return r.fulfill(json={"elements": ways})
    r.abort()


def until(fn, what, t=15):
    end = time.time() + t
    while time.time() < end:
        if fn(): return
        page.wait_for_timeout(100)
    raise AssertionError(what + " | page says: " + page.locator("#msg").inner_text())


exe = "/tmp/bikegps_tls"
obj = "/tmp/bikegps_bearssl"; os.makedirs(obj, exist_ok=True)
subprocess.check_call("gcc -O1 -c -DBR_AES_X86NI=0 -DBR_SSE2=0 -I%s/lib/bearssl/src %s/lib/bearssl/src/*.c" % (ROOT, ROOT), shell=True, cwd=obj)
subprocess.check_call(["g++", "-std=c++17", "-O1", "-g", "-Wall", "-fsanitize=address,undefined", "-I" + ROOT + "/src", "-I" + ROOT + "/lib/bearssl/src", ROOT + "/test/host/tls_proxy_main.cpp",
                       ROOT + "/src/tls_proxy.cpp", *glob.glob(obj + "/*.o"), "-o", exe, "-lmbedx509", "-lmbedcrypto"])
threading.Thread(target=device, daemon=True).start()
proxy = subprocess.Popen([exe, str(HTTPS), str(HTTP)])
try:
    with sync_playwright() as pw:
        b = pw.chromium.launch(channel="chrome", args=["--no-sandbox", "--no-proxy-server", "--host-resolver-rules=MAP bikegps.test 127.0.0.1"])
        ctx = b.new_context(viewport={"width": 390, "height": 844}, geolocation={"latitude": 28.6129, "longitude": 77.2295, "accuracy": 2000}, permissions=["geolocation"])
        ctx.route("**/*", fake)
        page = ctx.new_page()
        errors = []; page.on("pageerror", lambda e: errors.append(str(e)))
        page.goto(f"http://bikegps.test:{HTTP}/")
        page.click("#phoneGps")
        page.wait_for_timeout(1500)
        page.locator("#phoneHelp").scroll_into_view_if_needed(); page.screenshot(path="/tmp/https_help.png")
        page.click("#secureLink", no_wait_after=True)
        page.wait_for_selector("#details-button")                    # Chrome's certificate warning
        page.click("#details-button"); page.click("#proceed-link", no_wait_after=True)
        page.wait_for_selector("#phoneGps")
        assert page.url.startswith("https://") and page.evaluate("isSecureContext")
        until(lambda: "Rough position" in page.locator("#msg").inner_text(), "cell-tower position explained")
        assert not fixes, "a rough position is not sent as a fix"
        n = 0
        def move():
            global n
            n += 1
            ctx.set_geolocation({"latitude": 28.6129 + n * 0.00008, "longitude": 77.2295, "accuracy": 6})
            page.wait_for_timeout(1000)
        for _ in range(6): move()
        assert len(fixes) >= 5, fixes
        assert abs(float(fixes[-1][1]["spd"]) - 8.9) < 2.5 and float(fixes[-1][1]["dir"]) < 1, fixes[-1]
        until(lambda: "Phone GPS" in page.locator("#gpsChip").inner_text(), "phone position used")
        k = len(fixes); page.wait_for_timeout(7000)
        assert len(fixes) > k and "spd" not in fixes[-1][1], "position repeated while standing still"
        page.fill("#q", "28.6200, 77.2300"); page.press("#q", "Enter")
        page.locator("#results button").first.click()
        until(lambda: len(uploads) == 1, "route uploaded")
        p = uploads[0]; assert p.startswith(b"BGR1\n") and p.endswith(b"E\n") and b"\nW " in p and len(p) > 15000, len(p)
        until(lambda: "Navigating" in page.locator("#msg").inner_text(), "upload confirmed")
        page.wait_for_timeout(1500); page.screenshot(path="/tmp/https_nav.png")
        state["off"] = True
        until(lambda: len(uploads) == 2, "automatic re-route")
        assert uploads[1].endswith(b"E\n")
        k = len(fixes); page.goto(f"https://bikegps.test:{HTTPS}/")
        def again():
            move(); return len(fixes) > k + 1
        until(again, "phone GPS resumes after a reload")
        # a second phone must not be locked out while the first one stays busy
        took = []
        def second():
            t = time.time()
            r = subprocess.run(["curl", "-skm", "20", "--noproxy", "*", f"https://127.0.0.1:{HTTPS}/api/trail"], capture_output=True)
            took.append((time.time() - t, r.stdout.startswith(b"[[28.6,77.2]") and r.stdout.endswith(b"]")))
        threading.Thread(target=second).start()
        until(lambda: took, "second phone served", 25)
        assert took[0][1], "second phone got the full reply"
        k = len(fixes); move(); move(); move()
        assert len(fixes) > k, "first phone goes on"
        print(f"second phone served after {took[0][0]:.1f} s")
        assert not errors, errors
        assert proxy.poll() is None, "proxy crashed"
        print(f"https OK: {len(fixes)} live positions, uploads {[len(u) for u in uploads]} bytes")
        b.close()
finally:
    proxy.kill()
