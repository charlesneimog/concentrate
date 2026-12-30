"""Exercise Concentrate against simulated compositor sockets and its streaming HTTP API."""

import contextlib
import http.client
import json
import os
from pathlib import Path
import queue
import socket
import socketserver
import sqlite3
import struct
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request


class Wayland:
    def __init__(self):
        self.server, self.client = socket.socketpair()
        self.ready = threading.Event()
        self.notification = None
        self.output = threading.Lock()
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.thread.start()

    @staticmethod
    def word(value):
        return struct.pack("=I", value)

    @staticmethod
    def string(value):
        data = value.encode() + b"\0"
        return Wayland.word(len(data)) + data + b"\0" * (-len(data) % 4)

    def send(self, object_id, opcode, arguments=b""):
        header = struct.pack("=II", object_id, ((len(arguments) + 8) << 16) | opcode)
        with self.output:
            self.server.sendall(header + arguments)

    def run(self):
        try:
            stream = self.server.makefile("rb")
            objects = {}
            while header := stream.read(8):
                object_id, size_opcode = struct.unpack("=II", header)
                opcode = size_opcode & 65535
                payload = stream.read((size_opcode >> 16) - 8)
                if object_id == 1:
                    new_id = struct.unpack("=I", payload[:4])[0]
                    if opcode == 1:
                        objects[new_id] = "registry"
                        for name, interface in enumerate(("wl_seat", "ext_idle_notifier_v1"), 1):
                            self.send(new_id, 0, self.word(name) + self.string(interface) + self.word(1))
                    elif opcode == 0:
                        self.send(new_id, 0, self.word(1))
                        self.send(1, 1, self.word(new_id))
                elif objects.get(object_id) == "registry" and opcode == 0:
                    name, length = struct.unpack("=II", payload[:8])
                    version, new_id = struct.unpack("=II", payload[8 + ((length + 3) & ~3):])
                    assert version == 1
                    objects[new_id] = "notifier" if name == 2 else "seat"
                elif objects.get(object_id) == "notifier" and opcode == 1:
                    self.notification, timeout, seat = struct.unpack("=III", payload)
                    assert timeout >= 30000 and objects[seat] == "seat"
                    self.ready.set()
        except (OSError, EOFError):
            pass

    def idle(self, enabled):
        assert self.ready.wait(3), "compositor idle protocol was not bound"
        self.send(self.notification, 0 if enabled else 1)

    def close(self):
        with contextlib.suppress(OSError):
            self.server.shutdown(socket.SHUT_RDWR)
        self.server.close()
        self.client.close()
        self.thread.join(timeout=2)


class Niri(socketserver.ThreadingUnixStreamServer):
    daemon_threads = True

    def __init__(self, path):
        self.current = {"id": 1, "title": "Planning Markov chain", "app_id": "editor", "is_focused": True}
        self.events = []
        self.queries = 0
        self.guard = threading.Lock()
        super().__init__(path, NiriConnection)
        self.thread = threading.Thread(target=self.serve_forever, daemon=True)
        self.thread.start()

    def focus(self, window):
        self.current = window
        with self.guard:
            for stream in tuple(self.events):
                with contextlib.suppress(OSError):
                    stream.sendall(b'{"WindowFocusChanged":{"id":1}}\n')

    def close(self):
        self.shutdown()
        self.server_close()
        self.thread.join(timeout=2)


class NiriConnection(socketserver.StreamRequestHandler):
    def handle(self):
        request = self.rfile.readline().strip()
        if request == b'"FocusedWindow"':
            self.server.queries += 1
            payload = {"Ok": {"FocusedWindow": self.server.current}}
            self.wfile.write(json.dumps(payload).encode() + b"\n")
        if request == b'"EventStream"':
            self.wfile.write(b'{"Ok":"Handled"}\n')
            with self.server.guard:
                self.server.events.append(self.request)
            try:
                self.rfile.read()
            finally:
                with self.server.guard:
                    self.server.events.remove(self.request)


class Hyprland(socketserver.ThreadingUnixStreamServer):
    daemon_threads = True

    def __init__(self, path):
        super().__init__(path, HyprlandConnection)
        self.thread = threading.Thread(target=self.serve_forever, daemon=True)
        self.thread.start()

    def close(self):
        self.shutdown()
        self.server_close()
        self.thread.join(timeout=2)


class HyprlandConnection(socketserver.BaseRequestHandler):
    def handle(self):
        command = self.request.recv(512)
        assert command == b"j/activewindow", command
        self.request.sendall(b'{"class":"kitty","title":"Writing","address":"0x1234"}')


class Stream:
    def __init__(self, port):
        self.connection = http.client.HTTPConnection("127.0.0.1", port, timeout=20)
        self.connection.request("GET", "/api/v1/stream")
        self.response = self.connection.getresponse()
        assert self.response.status == 200
        assert self.response.getheader("Content-Type") == "text/event-stream"
        self.frames = queue.Queue()
        self.reader = threading.Thread(target=self.receive, daemon=True)
        self.reader.start()

    def receive(self):
        try:
            while line := self.response.readline():
                if line.startswith(b"data: "):
                    self.frames.put(json.loads(line[6:]))
        except (OSError, ValueError, http.client.HTTPException):
            pass

    def close(self):
        self.connection.close()
        self.reader.join(timeout=2)
        self.response.close()

    def wait(self, predicate, timeout=7):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            try:
                frame = self.frames.get(timeout=max(.01, deadline - time.monotonic()))
            except queue.Empty:
                break
            if predicate(frame):
                return frame
        raise AssertionError("stream did not publish the expected update")


def call(port, path, body=None, headers=None, status=200):
    method = "POST" if body is not None else "GET"
    data = json.dumps(body).encode() if body is not None else None
    request = urllib.request.Request(
        f"http://127.0.0.1:{port}{path}", data=data, method=method,
        headers={"Content-Type": "application/json", **(headers or {})},
    )
    try:
        response = urllib.request.urlopen(request, timeout=5)
    except urllib.error.HTTPError as error:
        response = error
    with response:
        assert response.status == status, (path, response.status, response.read())
        return json.load(response) if "application/json" in response.headers.get("Content-Type", "") else response.read()


def port_number():
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        return listener.getsockname()[1]


def wait_service(port, process):
    deadline = time.monotonic() + 6
    while time.monotonic() < deadline:
        assert process.poll() is None, "Concentrate exited before becoming ready"
        try:
            call(port, "/api/v1/version")
            return
        except urllib.error.URLError:
            time.sleep(.04)
    raise AssertionError("Concentrate did not start")


def stop(process):
    if process.poll() is not None:
        raise AssertionError(f"Concentrate exited with {process.returncode}")
    process.terminate()
    assert process.wait(timeout=6) == 0, "Concentrate did not shut down cleanly"


def test_niri(binary, root, env):
    niri = Niri(str(root / "niri.sock"))
    wayland = Wayland()
    port = port_number()
    service = subprocess.Popen(
        [binary, "--port", str(port), "--ping", "1"], pass_fds=(wayland.client.fileno(),),
        env={**env, "NIRI_SOCKET": str(root / "niri.sock"), "WAYLAND_SOCKET": str(wayland.client.fileno())},
    )
    wayland.client.close()
    streams = []
    try:
        wait_service(port, service)
        stream = Stream(port)
        streams.append(stream)
        initial = stream.wait(lambda frame: frame.get("current", {}).get("app_id") == "editor")
        assert initial["idle_protocol"] and initial["behavior"]["state"] == "UNKNOWN"
        assert initial["behavior"]["status"] == "active"
        streams.append(Stream(port))
        call(port, "/api/v1/stream", status=503)
        assert call(port, "/api/v1/dashboard")["recurring"] == []
        selection = call(port, "/api/v1/task/set_current", {"id": "example-task"})
        assert selection["task_version"] > initial["task_version"]
        selected = stream.wait(lambda frame: frame["task_id"] == "example-task")
        assert selected["task_version"] >= selection["task_version"] and not selected["task_ready"]
        cleared = call(port, "/api/v1/task/set_current", {"id": ""})
        assert cleared["task_version"] > selected["task_version"]
        assert call(port, "/api/v1/task/set_current", {"id": ""}) == cleared
        stream.wait(lambda frame: frame["task_id"] == "" and frame["task_version"] == cleared["task_version"])
        page = call(port, "/")
        assert b'id="ai-dock"' not in page and b'id="ai-show-chat"' not in page
        for component in (b'view-tasks', b'view-assistant', b'ai-compose', b'session-stats'):
            assert page.count(b'id="' + component + b'"') == 1, component
        assert page.index(b'data-view="assistant"') < page.index(b'data-view="agenda"') < page.index(b'data-view="tasks"')
        assert b'<title>Concentrate \xc2\xb7 AI Chat</title>' in page
        assert b'AssistantView' in call(port, "/views/assistantView.js")
        assert page.count(b'id="view-studio"') == 1
        for view in ("studioView", "activityLog", "dayView"):
            assert b"export" in call(port, f"/views/{view}.js")
        base = "/api/v1/ai/"
        call(port, base + "studio_save", {"profile": {"about": "Researcher"}, "weekly_posts": 3})
        studio = call(port, base + "studio", {})
        assert studio["profile"]["about"] == "Researcher" and studio["weekly_posts"] == 3
        call(port, base + "studio_save", {"weekly_posts": 99}, status=400)
        assert call(port, base + "models", {}) == []
        assert b'AgendaView' in call(port, "/views/agendaView.js")
        assert call(port, base + "calendar_day", {"date": "2026-01-01"})["connected"] is False
        agents = call(port, base + "config", {})["agents"]
        assert "calendar" in agents["daily_plan"]["tools"] and "calendar" in agents["focus_check"]["tools"]
        call(port, base + "agent", {**agents["research"], "tools": ["calendar", "research"]}, status=400)
        models = root / "Models"
        (models / "nested").mkdir(parents=True)
        for name in ("a.gguf", "nested/a.gguf", "nested/b model.GGUF", "Modelfile", "a.gguf.metadata",
                     "split-00002-of-00002.gguf"):
            (models / name).touch()
        assert call(port, base + "models", {}) == [
            {"name": Path(name).stem, "path": str(models / name)}
            for name in ("a.gguf", "nested/a.gguf", "nested/b model.GGUF")
        ]
        assert call(port, base + "config", {})["permissions"]["mode"] == "suggest"
        call(port, base + "config", {}, {"Origin": "https://example.org"}, status=403)
        call(port, base + "schedule", {"name": "bad"}, status=400)
        chat = call(port, base + "new", {"title": "Strategy", "agent": "activity"})
        turn = {**chat, "agent": "activity", "prompt": "Review my morning"}
        call(port, base + "chat", {**turn, "model": "relative.gguf"}, status=400)
        call(port, base + "chat", {**turn, "prompt": "API_KEY=test"}, status=400)
        events = [json.loads(line) for line in call(port, base + "chat", turn).splitlines() if line]
        assert events[-1]["done"] is False and "GGUF" in events[-2]["error"]
        assert call(port, base + "messages", chat)[0]["content"] == turn["prompt"]
        logged = call(port, base + "runs", {})[0]
        assert logged["status"] == "failed" and "GGUF" in logged["error"] and logged["title"] == turn["prompt"]
        call(port, base + "model", {"path": str(models / "nested/b model.GGUF")})
        call(port, "/api/v1/focus/rules", {"task_title": "Markov chain", "allowed_app_ids": ["editor"]})
        confirmed = stream.wait(lambda frame: frame["behavior"]["confirmed_state"] == "FOCUSED_WORK",
                                timeout=12)
        assert confirmed["behavior"]["temporal"]["elapsed_seconds"] >= 8
        call(port, "/api/v1/task/recurring_tasks", {"name": "Meeting", "appIds": ["video-call"], "color": "blue"})
        call(port, "/api/v1/task/recurring_tasks", {"name": "Meeting", "appIds": ["video-call"], "color": "red"})
        assert call(port, "/api/v1/task/recurring_tasks")[0]["color"] == "red"
        wayland.idle(True)
        stream.wait(lambda frame: frame["behavior"]["state"] == "IDLE")
        wayland.idle(False)
        stream.wait(lambda frame: frame["behavior"]["state"] == "FOCUSED_WORK")
        niri.focus(None)
        stream.wait(lambda frame: frame["behavior"]["status"] == "no_window")
        niri.focus({"id": 7, "title": "References", "app_id": "firefox", "is_focused": True})
        stream.wait(lambda frame: frame["current"].get("app_id") == "firefox")
        call(port, "/api/v1/special_project", {"app_id": "docs.example", "title": "Markov chain",
                                               "focus": True}, {"Origin": "moz-extension://test"})
        stream.wait(lambda frame: frame["current"].get("app_id") == "docs.example")
        call(port, "/api/v1/behavior/settings", {"auto_resume_minutes": 1, "observation_windows": [3, 10, 45]})
        stream.wait(lambda frame: len(frame["behavior"]["windows"]) == 3)
        call(port, "/api/v1/monitoring", {"enabled": False, "privacy_pause": True})
        paused = stream.wait(lambda frame: frame["behavior"]["status"] == "privacy_pause")
        assert paused["current"] == {} and paused["monitoring_mode"] == "privacy_pause"
        paused_queries = niri.queries
        niri.focus({"id": 10, "title": "PRIVATE", "app_id": "editor", "is_focused": True})
        call(port, "/api/v1/monitoring", {"enabled": True}, status=409)
        call(port, "/api/v1/special_project", {"app_id": "private.example", "title": "PRIVATE", "focus": True})
        assert niri.queries == paused_queries
        call(port, "/api/v1/pomodoro/state", {"is_running": True, "phase": "short-break-1", "time_left": 60})
        assert call(port, "/api/v1/monitoring")["mode"] == "privacy_pause"
        call(port, "/api/v1/monitoring", {"enabled": True, "privacy_pause": False})
        stream.wait(lambda frame: frame["behavior"]["state"] == "BREAK")
        niri.focus({"id": 11, "title": "Markov chain", "app_id": "editor", "is_focused": True})
        call(port, "/api/v1/pomodoro/state", {"is_running": False, "phase": "focus-1"})
        stream.wait(lambda frame: frame["current"].get("title") == "Markov chain")
        model = call(port, "/api/v1/behavior/model?steps=4")
        assert model["steps"] == 4 and len(model["matrix"]) == 7
        assert "UNKNOWN" not in model["states"]
        for index, row in enumerate(model["matrix"]):
            assert row["probabilities"][index] == 0
            assert abs(sum(row["probabilities"]) - 1) < 1e-9
        profile = call(port, "/api/v1/behavior/model?duration_state=2&occupancy=1")["duration_profile"]
        assert profile["state"] == "FOCUSED_WORK" and len(profile["histogram"]) == 14
        assert "survival" in profile
        call(port, "/api/v1/behavior/settings", {"duration": {"bins_seconds": [60, 15]}}, status=400)
        settings = call(port, "/api/v1/behavior/settings",
                        {"duration": {"bins_seconds": [15, 60, 180], "horizons_minutes": [3, 10]}})
        assert settings["duration"]["horizons_minutes"] == [3, 10]
        assert len(call(port, "/api/v1/behavior/model")["duration_profile"]["histogram"]) == 4
        assert call(port, "/api/v1/behavior/history?days=7")["daily"]
        call(port, "/api/v1/behavior/settings", {"observation_windows": [99]}, status=400)
        call(port, "/api/v1/current", headers={"Host": "outside.example"}, status=403)
        call(port, "/api/v1/monitoring", {"enabled": False}, headers={"Origin": "https://outside.example"}, status=403)
        stop(service)
        with sqlite3.connect(Path(env["XDG_DATA_HOME"]) / "concentrate" / "data.sqlite") as db:
            assert db.execute("SELECT count(*) FROM focus_log WHERE title='PRIVATE'").fetchone()[0] == 0
            assert db.execute("SELECT count(*) FROM behavior_observations").fetchone()[0] > 0
            assert db.execute("SELECT count(*) FROM behavior_transitions").fetchone()[0] == 0
            measured = db.execute("SELECT state,next_state,seconds FROM behavior_durations").fetchall()
            assert len(measured) == 1 and measured[0][0] == 1 and measured[0][1] is None
            assert measured[0][2] >= 8
    finally:
        if service.poll() is None:
            service.kill()
            service.wait(timeout=3)
        for stream in streams:
            stream.close()
        wayland.close()
        niri.close()


def test_hyprland(binary, root, env):
    instance = root / "hypr" / "test"
    instance.mkdir(parents=True)
    hypr = Hyprland(str(instance / ".socket.sock"))
    port = port_number()
    service = subprocess.Popen([binary, "--port", str(port), "--ping", "1"],
                               env={**env, "HYPRLAND_INSTANCE_SIGNATURE": "test"})
    stream = None
    try:
        wait_service(port, service)
        stream = Stream(port)
        observed = stream.wait(lambda frame: frame.get("current", {}).get("app_id") == "kitty")
        assert observed["current"]["window_id"] == 0x1234
        assert call(port, "/api/v1/ai/config", {})["model"]["path"] == str(root / "Models/nested/b model.GGUF")
        history = call(port, "/api/v1/ai/history", {"query": "morning"})
        assert len(history) == 1 and history[0]["title"] == "Strategy"
        rows = call(port, "/api/v1/ai/messages", {"id": history[0]["id"]})
        assert len(rows) == 2 and "GGUF" in rows[-1]["metadata"]["error"]
        stop(service)
    finally:
        if service.poll() is None:
            service.kill()
            service.wait(timeout=3)
        if stream:
            stream.close()
        hypr.close()


def main():
    with tempfile.TemporaryDirectory(prefix="concentrate-service-") as content:
        root = Path(content)
        env = os.environ.copy()
        for name in ("WAYLAND_SOCKET", "WAYLAND_DISPLAY", "NIRI_SOCKET", "HYPRLAND_INSTANCE_SIGNATURE"):
            env.pop(name, None)
        env.update(
            HOME=content, XDG_RUNTIME_DIR=content, XDG_DATA_HOME=str(root / "data"),
            DBUS_SESSION_BUS_ADDRESS="unix:path=" + str(root / "unused-session"),
            DBUS_SYSTEM_BUS_ADDRESS="unix:path=" + str(root / "unused-system"),
        )
        test_niri(sys.argv[1], root, env)
        test_hyprland(sys.argv[1], root, env)


if __name__ == "__main__":
    main()
