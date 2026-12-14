#!/usr/bin/env python3
"""Exercise the real MicroDuck UI against a local fixture or a read-only board URL."""

import argparse
import base64
import json
import mimetypes
import re
import sys
import time
from contextlib import contextmanager, nullcontext
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from queue import SimpleQueue
from threading import Event, Thread
from urllib.parse import parse_qs, unquote, urlsplit

try:
    from playwright.sync_api import Error as PlaywrightError
    from playwright.sync_api import expect, sync_playwright
except ImportError:
    raise SystemExit("Install Playwright with: python -m pip install -r tools/ci/view-e2e.lock") from None

STATIC = Path(__file__).resolve().parents[2] / "daemons/view/static"
TABS = ("gamepad", "imu", "cam", "voice", "tof")
FIRMWARE = {"size": 4096, "crc32": 0x1A2B3C4D}
RUMBLE = {"left": 30, "right": 60, "duration": 240}
STOP = {"left": 0, "right": 0, "duration": 0}
TRANSCRIPT = "MicroDuck deterministic transcript"
TEST_LOG = "Synthetic microphone ready"
PLACEHOLDER_JPEG = base64.b64decode(
    "/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAgGBgcGBQgHBwcJCQgKDBQNDAsLDBgR"
    "EBQdGh8eHRodHCAkLi8nICIsIxwcKDcpLDAxNDQ0Hyc5PTgyPC4zNDL/2wBDAQkJ"
    "CQwLDBgNDRgyIRwhMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIy"
    "MjIyMjIyMjIyMjIyMjL/wAARCAABAAEDASIAAhEBAxEB/8QAFQABAQAAAAAAAAAA"
    "AAAAAAAAAAj/xAAUEAEAAAAAAAAAAAAAAAAAAAAA/8QAFAEBAAAAAAAAAAAAAAAA"
    "AAAAAP/EABQRAQAAAAAAAAAAAAAAAAAAAAD/2gAMAwEAAhEDEQA/AJ/AB//Z"
)

TOF_DISTANCES = [312 + i * 19 if i not in (5, 26, 59) else -1 for i in range(64)]
# Snapshot and event fields follow the view.js consumers. Keep the values distinct.
SNAPSHOTS = {
    "gamepad": {
        "online": True, "age_ms": 10, "state": "online", "input": "/dev/input/event0",
        "buttons": 1, "dx": -1, "dy": 0, "lx": 0.25, "ly": -0.5, "rx": -0.125, "ry": 0.75,
        "lt": 0.2, "rt": 0.6, "paired": 1, "trusted": 1, "connected": 1,
    },
    "imu": {
        "online": True, "age_ms": 8, "valid": True, "mask": 1, "seq": 42,
        "euler": [1.5, -2.0, 3.0], "flags": 0, "sensor_error": 0,
        "status": {
            "baud": 2000000, "rate": 200, "mask": 1, "cal_mode": 0, "cal_state": 0,
            "poses": 0, "samples": 0, "sensor_error": 0, "rx_errors": 0, "tx_errors": 0,
            "crc_errors": 0, "tx_dropped": 0, "missed": 0, "dma_timeouts": 0, "dma_errors": 0,
            "host_overruns": 0, "host_frame_errors": 0,
        },
    },
    "cam": {
        "online": True, "age_ms": 12, "codec": "mjpeg", "sensor": "IMX219", "device": "/dev/video0",
        "width": 640, "height": 480, "fps": 20, "actual_fps": 19.5, "actual_kbps": 1134,
        "bitrate_kbps": 1200, "quality": 85, "gop": 30, "hflip": False, "vflip": False,
        "generation": 3, "frame_seq": 700, "dropped": 2, "viewers": 1, "presets": ["640x480", "1280x720"],
    },
    "tof": {
        "online": True, "valid": True, "state": "ranging", "age_ms": 4, "seq": 820,
        "device": "/dev/spidev3.0", "resolution": 64, "grid": 8, "freq_hz": 15, "actual_fps": 14.9,
        "spi_hz": 3000000, "spi_read_us": 2180, "integration_ms": 5, "sharpener_pct": 14,
        "target_order": "closest", "ranging_mode": "continuous", "idle_sleep_ms": 0,
        "hflip": False, "vflip": False, "rotate_deg": 0, "min_mm": 312, "center_mm": 910,
        "valid_count": 61, "reconnects": 2, "disconnects": 1, "spi_errors": 3, "error": "-",
        "distance_mm": TOF_DISTANCES, "status": [5 if mm >= 0 else 255 for mm in TOF_DISTANCES],
        "signal": [400 - i * 3 for i in range(64)], "sigma_mm": [2 + i % 6 for i in range(64)],
    },
    "voice": {
        "online": True, "ev": "telemetry", "state": "LISTENING", "connecting": False,
        "rms_db": -24.5, "gain": 12.0, "kws_score": 0.61,
    },
}
VOICE_EVENTS = (
    {"ev": "status", "state": "IDLE", "connecting": False, "wakes": 7, "rejects": 2, "peak_mb": 51.5,
     "config": {"kws_engine": "tcn-friday", "asr_primary": "cpu-zipformer-small", "verify": False}},
    {"ev": "state", "v": "LISTENING", "ts": 1700000000000},
    {"ev": "asr_final", "role": "primary", "backend": "cpu-zipformer-small",
     "text": TRANSCRIPT, "ttft_ms": 32, "ts": 1700000000050},
    {"ev": "log", "tag": "SYS", "level": "info", "msg": TEST_LOG, "ts": 1700000000100},
)


class FixtureHandler(BaseHTTPRequestHandler):
    def log_message(self, _format, *_args):
        pass

    def reply(self, status, content_type, data):
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def reply_json(self, status_code, /, **data):
        self.reply(status_code, "application/json", json.dumps(data).encode("utf-8"))

    def serve_events(self, module):
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Cache-Control", "no-cache")
        self.end_headers()

        def emit(data):
            self.wfile.write(f"data: {json.dumps(data)}\n\n".encode("utf-8"))
            self.wfile.flush()

        try:
            if module == "voice":
                for item in VOICE_EVENTS:
                    emit(item)
            while not self.server.stopping.is_set():
                emit(SNAPSHOTS[module])
                self.server.stopping.wait(0.12)
        except ConnectionError:
            # EventSource is closed whenever the user changes tabs.
            pass

    def do_GET(self):  # noqa: N802  # BaseHTTPRequestHandler dispatches this method by HTTP verb.
        target = urlsplit(self.path)
        path = target.path
        if path == "/api/events":
            module = parse_qs(target.query).get("module", [None])[0]
            if module in SNAPSHOTS:
                self.serve_events(module)
            else:
                self.reply_json(404, ok=False, error="unknown module")
            return
        if path == "/api/cam/stream.mjpeg":
            self.reply(200, "image/jpeg", PLACEHOLDER_JPEG)
            return
        if path == "/api/cam/stream.mp4":
            self.reply(200, "video/mp4", b"")
            return
        if path == "/api/thermal":
            self.reply_json(200, temperature_mc=76444, frequency_khz=816000, state="HOT")
            return
        if path == "/" or path.startswith("/static/"):
            name = "index.html" if path == "/" else unquote(path.removeprefix("/static/"))
            asset = (STATIC / name).resolve()
            if asset.is_relative_to(STATIC) and asset.is_file():
                media_type = {".js": "application/javascript", ".css": "text/css"}.get(asset.suffix)
                media_type = media_type or mimetypes.guess_type(asset.name)[0] or "application/octet-stream"
                self.reply(200, media_type, asset.read_bytes())
                return
        self.reply_json(404, ok=False, error="not found")

    def do_POST(self):  # noqa: N802  # BaseHTTPRequestHandler dispatches this method by HTTP verb.
        path = urlsplit(self.path).path
        endpoint = re.fullmatch(r"/api/(gamepad|imu|cam|voice|tof|view)/([\w/-]+)", path)
        if not endpoint:
            self.reply_json(404, ok=False, error="unknown endpoint")
            return
        try:
            length = int(self.headers.get("Content-Length", 0))
            if self.headers.get_content_type() != "application/json" or not 0 < length <= 65536:
                raise ValueError("expected JSON request body")
            payload = json.loads(self.rfile.read(length))
            if not isinstance(payload, dict):
                raise ValueError("expected JSON object")
        except ValueError:
            self.reply_json(400, ok=False, error="invalid request")
            return
        module, action = endpoint.groups()
        if (module, action) == ("view", "presence"):
            self.reply_json(200, temperature_mc=76444, frequency_khz=816000, state="HOT")
            return
        self.server.posts.put((module, action, payload))
        if (module, action, payload) == ("gamepad", "rumble", STOP):
            self.reply_json(400, ok=False, error="mock rejected")
        elif (module, action) == ("imu", "firmware"):
            self.reply_json(200, ok=True, **FIRMWARE)
        elif module == "tof":
            self.reply_json(200, ok=True, status={**SNAPSHOTS["tof"], **(payload if action == "set" else {})})
        elif (module, action) == ("cam", "webrtc/offer"):
            self.reply_json(200, ok=False, error="webrtc_sdp")
        else:
            self.reply_json(200, ok=True)


@contextmanager
def fixture():
    with ThreadingHTTPServer(("127.0.0.1", 0), FixtureHandler) as server:
        server.posts = SimpleQueue()
        server.stopping = Event()
        worker = Thread(target=server.serve_forever, kwargs={"poll_interval": 0.1}, daemon=True)
        worker.start()
        try:
            yield f"http://127.0.0.1:{server.server_port}/", server.posts
        finally:
            server.stopping.set()
            server.shutdown()
            worker.join()


def launch_browser(chromium):
    for channel in (None, "chrome", "msedge"):
        try:
            browser = chromium.launch(headless=True, **({"channel": channel} if channel else {}))
        except PlaywrightError as error:
            print(f"[INFO] {channel or 'Playwright Chromium'} unavailable: {str(error).splitlines()[0]}")
        else:
            print(f"[INFO] Browser: {channel or 'Playwright Chromium'} {browser.version}")
            return browser
    raise RuntimeError("Install Chromium with: python -m playwright install chromium")


def activate(page, module):
    tab = page.locator(f"#tab-{module}")
    tab.click()
    expect(tab).to_have_attribute("aria-selected", "true")
    expect(page.locator(f"#page-{module}")).to_be_visible()


def gamepad(page, posts):
    activate(page, "gamepad")
    expect(page.locator("#active-link")).to_have_text("在线")
    expect(page.locator("#pad-connected")).to_have_class(re.compile(r"\bon\b"))
    expect(page.locator("#pad-left")).to_have_text("0.250 / -0.500")
    expect(page.locator("#pad-trigger")).to_have_text("0.200 / 0.600")
    for name, value in RUMBLE.items():
        page.locator(f"#rumble-{name}").fill(str(value))
    page.locator("#rumble-form button[type=submit]").click()
    expect(page.locator("#pad-notice")).to_have_text("已发送")
    assert posts.get_nowait() == ("gamepad", "rumble", RUMBLE)


def imu(page, posts):
    activate(page, "imu")
    for name, expected in (("roll", "+1.50"), ("pitch", "-2.00"), ("yaw", "+3.00"), ("imu-seq", "# 42")):
        expect(page.locator(f"#{name}")).to_have_text(expected)
    page.locator('[data-imu="firmware"]').click()
    expect(page.locator("#firmware-size")).to_have_text("4096 B")
    expect(page.locator("#firmware-crc")).to_have_text("1a2b3c4d")
    assert posts.get_nowait() == ("imu", "firmware", {})


def cam(page):
    activate(page, "cam")
    expect(page.locator("#active-link")).to_have_text("在线")
    expect(page.locator("#cam-res")).to_have_value("640x480")
    expect(page.locator("#cam-fps")).to_have_value("20")
    expect(page.locator("#cam-actual_fps")).to_have_text("19.5 fps")
    expect(page.locator("#cam-img")).to_be_visible()
    expect(page.locator("#cam-shot")).to_be_enabled()


def thermal(page):
    expect(page.locator("#thermal-status")).to_have_text("SoC 76.4 °C · 高温 · CPU 816 MHz")


def cam_lifecycle(page):
    image = page.locator("#cam-img")

    def set_hidden(hidden):
        page.evaluate("""hidden => {
            Object.defineProperty(document, 'hidden', {configurable: true, value: hidden})
            document.dispatchEvent(new Event('visibilitychange'))
        }""", hidden)

    set_hidden(True)
    expect(image).to_be_hidden()
    assert image.get_attribute("src") is None
    set_hidden(False)
    expect(image).to_be_visible()

    page.evaluate("window.dispatchEvent(new PageTransitionEvent('pagehide', {persisted: true}))")
    expect(image).to_be_hidden()
    assert image.get_attribute("src") is None
    page.evaluate("window.dispatchEvent(new PageTransitionEvent('pageshow', {persisted: true}))")
    expect(image).to_be_visible()

    page.locator("#cam-pause").click()
    set_hidden(True)
    set_hidden(False)
    expect(image).to_be_hidden()
    assert image.get_attribute("src") is None
    page.locator("#cam-pause").click()
    expect(image).to_be_visible()
    page.evaluate("delete document.hidden")


def voice(page):
    activate(page, "voice")
    expect(page.locator("#active-link")).to_have_text("聆听中")
    expect(page.locator("#voice-kws-engine")).to_have_value("tcn-friday")
    expect(page.locator('#voice-pipeline [data-vstate="LISTENING"]')).to_have_class(re.compile(r"\bactive\b"))
    expect(page.locator("#voice-p-text")).to_have_text(TRANSCRIPT)
    expect(page.locator("#voice-log-box")).to_contain_text(TEST_LOG)
    expect(page.locator("#voice-log-box")).to_contain_text(TRANSCRIPT)


def tof(page, posts):
    activate(page, "tof")
    expect(page.locator("#active-link")).to_have_text("在线")
    for field, value in (("min", "312 mm"), ("center", "910 mm"), ("fps", "14.9 fps"),
                         ("valid", "61 / 64"), ("spi", "2.18 ms"), ("counts", "2 / 1 / 3")):
        expect(page.locator(f"#tof-{field}")).to_have_text(value)
    canvas = page.locator("#tof-canvas")
    canvas.press("ArrowRight")
    expect(page.locator("#tof-zone-distance")).to_have_text("312 mm")
    page.locator("#tof-3d").click()
    expect(page.locator("#tof-3d")).to_have_attribute("aria-pressed", "true")
    expect(canvas).to_have_attribute("data-mode", "3d")
    page.locator("#tof-2d").click()
    expect(page.locator("#tof-2d")).to_have_attribute("aria-pressed", "true")

    for action in ("scan", "sleep"):
        page.locator(f"#tof-{action}").click()
        expect(page.locator("#tof-notice")).to_have_text("指令已提交")
        assert posts.get(timeout=2) == ("tof", action, {})

    fields = page.locator("#tof-form")
    fields.locator('[name="resolution"]').select_option("16")
    frequency = fields.locator('[name="freq_hz"]')
    expect(frequency).to_have_attribute("max", "60")
    frequency.fill("45")
    fields.locator('[name="hflip"]').check()
    expect(page.locator("#tof-save")).to_be_disabled()
    expect(page.locator("#tof-notice")).to_have_text("参数待应用")
    page.locator("#tof-apply").click()
    expect(page.locator("#tof-notice")).to_have_text("参数已提交")
    module, action, payload = posts.get(timeout=2)
    assert (module, action) == ("tof", "set")
    assert payload == {
        "resolution": 16, "freq_hz": 45, "integration_ms": 5, "sharpener_pct": 14,
        "target_order": "closest", "ranging_mode": "continuous", "rotate_deg": 0,
        "idle_sleep_ms": 0, "spi_hz": 3000000, "hflip": True, "vflip": False,
    }


def theme_and_navigation(page):
    document = page.locator("html")
    initial = document.get_attribute("data-theme")
    assert initial in {"light", "dark"}, initial
    button = page.locator("#theme-toggle")
    button.click()
    expect(document).to_have_attribute("data-theme", "light" if initial == "dark" else "dark")
    button.click()
    expect(document).to_have_attribute("data-theme", initial)
    nav = page.locator("#liquid-nav")
    expect(nav).to_be_visible()
    expect(nav).to_have_class(re.compile(r"\b(webgl-ready|fallback-mode)\b"))


def responsive(page, width, height):
    page.set_viewport_size({"width": width, "height": height})
    panels = ("#pad-canvas", "#imu-canvas", "#cam-viewport", "#voice-stage", "#tof-canvas")
    for module, panel in zip(TABS, panels, strict=True):
        activate(page, module)
        expect(page.locator(panel)).to_be_visible()
        viewport, scroll = page.evaluate("() => [window.innerWidth, document.documentElement.scrollWidth]")
        assert scroll <= viewport + 1, f"{module}: {scroll}px content in {viewport}px viewport"


def backend_error(page, posts):
    activate(page, "gamepad")
    with page.expect_response(lambda res: res.url.endswith("/api/gamepad/rumble") and res.request.method == "POST") as reply:
        page.locator("#rumble-stop").click()
    assert reply.value.status == 400
    assert reply.value.json() == {"ok": False, "error": "mock rejected"}
    notice = page.locator("#pad-notice")
    expect(notice).to_have_text("mock rejected")
    expect(notice).to_have_attribute("data-error", "true")
    assert posts.get_nowait() == ("gamepad", "rumble", STOP)
    assert posts.empty(), "unexpected additional API requests"


def run(browser, url, posts):
    errors = []
    offline = posts is not None
    failures = 0
    expect.set_options(timeout=4000)

    def check(label, test, *args):
        nonlocal failures
        try:
            test(*args)
        except Exception as error:
            print(f"[FAIL] {label}: {str(error) or type(error).__name__}")
            failures += 1
        else:
            print(f"[PASS] {label}")

    def console(message):
        if message.type != "error":
            return
        # Chromium reports a deliberately rejected HTTP response in the console.
        # Still fail on every script-originated console.error and other resource error.
        if (offline and message.location["url"] == f"{url}api/gamepad/rumble"
                and message.text == "Failed to load resource: the server responded with a status of 400 (Bad Request)"):
            return
        errors.append(f"console.error: {message.text} ({message.location['url']})")

    def response(reply):
        if urlsplit(reply.url).path.startswith("/static/") and reply.status >= 400:
            errors.append(f"static HTTP {reply.status}: {reply.url}")

    def read_only(route):
        if route.request.method in {"GET", "HEAD"}:
            route.continue_()
        elif route.request.method == "POST" and urlsplit(route.request.url).path == "/api/cam/webrtc/offer":
            route.fulfill(status=200, content_type="application/json",
                          body=json.dumps({"ok": False, "error": "webrtc_sdp"}))
        else:
            errors.append(f"blocked non-read-only request: {route.request.method} {route.request.url}")
            route.abort()

    def no_browser_errors():
        assert not errors, "\n".join(errors)

    def load(page):
        reply = page.goto(url)
        assert reply and reply.ok, f"main document HTTP {reply.status if reply else 'unavailable'}"
        expect(page.locator("#liquid-nav")).to_be_visible()

    with browser.new_context(viewport={"width": 1440, "height": 900}, reduced_motion="reduce",
                             service_workers="block") as context:
        if not offline:
            context.route("**/*", read_only)
        page = context.new_page()
        page.set_default_timeout(4000)
        page.on("pageerror", lambda error: errors.append(f"pageerror: {error}"))
        page.on("console", console)
        page.on("response", response)
        check("Page loads", load, page)
        if offline:
            check("SoC temperature, thermal state and CPU frequency", thermal, page)
            check("Gamepad SSE, connected state and rumble POST", gamepad, page, posts)
            check("IMU SSE and firmware POST", imu, page, posts)
            check("Camera SSE and placeholder image", cam, page)
            check("Camera stops when hidden and resumes only when unpaused", cam_lifecycle, page)
            check("Voice SSE, engine, stage, transcript and logs", voice, page)
            check("ToF SSE, depth views and configuration POST", tof, page, posts)
            check("Theme round-trip and WebGL2 navigation or fallback", theme_and_navigation, page)
            check("HTTP 400 displays a controlled error", backend_error, page, posts)
        check("1440x900: five tabs visible and no horizontal overflow", responsive, page, 1440, 900)
        check("390x844: five tabs visible and no horizontal overflow", responsive, page, 390, 844)
        check("Zero pageerror, console.error and static HTTP failures", no_browser_errors)
    return int(failures > 0)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--url", help="read-only smoke test against a running board")
    args = parser.parse_args()
    if args.url:
        url = urlsplit(args.url)
        if url.scheme not in {"http", "https"} or not url.hostname:
            parser.error("--url must be an HTTP(S) address")
    start = time.monotonic()
    result = 1
    try:
        with sync_playwright() as playwright:
            browser = launch_browser(playwright.chromium)
            try:
                with (nullcontext((args.url, None)) if args.url else fixture()) as (url, posts):
                    result = run(browser, url, posts)
            finally:
                browser.close()
    except (OSError, PlaywrightError, RuntimeError) as error:
        print(f"[FAIL] {error}", file=sys.stderr)
    print(f"[{'FAIL' if result else 'PASS'}] View E2E ({time.monotonic() - start:.2f} s)")
    return result


if __name__ == "__main__":
    raise SystemExit(main())
