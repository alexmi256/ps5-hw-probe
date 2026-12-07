#!/usr/bin/env python3
"""Host tests for tools/fault-recorder.py (issue #57).

No console is involved. The pure functions are exercised directly, and the
collector is run as a subprocess against local HTTP servers on 127.0.0.1.
"""
import importlib.util
import json
import os
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "tools" / "fault-recorder.py"


def load_module():
    spec = importlib.util.spec_from_file_location("fault_recorder", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


fr = load_module()


def metrics_text(power=110.0, game=1, gpu_clock=2230000000,
                 cpu_temp=50.0, fan=1.0, cpu_usage=0.4, firmware="13.60"):
    return "\n".join([
        "# HELP ps5_power_watts rail power",
        "# TYPE ps5_power_watts gauge",
        f"ps5_power_watts {power}",
        f'ps5_temperature_celsius{{sensor="cpu"}} {cpu_temp}',
        f'ps5_temperature_celsius{{sensor="soc0"}} {cpu_temp - 1}',
        f'ps5_temperature_celsius{{sensor="soc15"}} {cpu_temp + 1}',
        f'ps5_soc_clock_hertz{{domain="gpu"}} {gpu_clock}',
        'ps5_soc_clock_hertz{domain="cpu"} 3500000000',
        f"ps5_fan_duty_ratio {fan}",
        f"ps5_cpu_usage_ratio {cpu_usage}",
        f"ps5_game_running {game}",
        f'ps5_info{{firmware="{firmware}"}} 1',
        "",
    ])


def sample(epoch, power=110.0, game=1, temps=None, clocks=None):
    return {
        "ts": fr.iso_utc(epoch),
        "epoch": float(epoch),
        "ps5_power_watts": power,
        "ps5_temperature_celsius": temps if temps is not None else {"cpu": 50.0},
        "ps5_soc_clock_hertz": clocks if clocks is not None else
        {"gpu": 2230000000.0},
        "ps5_fan_duty_ratio": 1.0,
        "ps5_cpu_usage_ratio": 0.4,
        "ps5_game_running": game,
    }


class PureFunctionTests(unittest.TestCase):
    def test_metric_parse_keeps_every_sensor_and_domain(self):
        parsed = fr.sample_from_metrics(metrics_text(), 1000.0)
        self.assertAlmostEqual(parsed["ps5_power_watts"], 110.0)
        self.assertEqual(sorted(parsed["ps5_temperature_celsius"]),
                         ["cpu", "soc0", "soc15"])
        self.assertEqual(sorted(parsed["ps5_soc_clock_hertz"]),
                         ["cpu", "gpu"])
        self.assertEqual(parsed["ps5_game_running"], 1)
        self.assertEqual(parsed["ps5_info"]["firmware"], "13.60")

    def test_metric_parse_skips_nan_and_inf(self):
        parsed = fr.sample_from_metrics(
            "ps5_power_watts NaN\nps5_fan_duty_ratio +Inf\n"
            "ps5_game_running 0\n", 1000.0)
        self.assertIsNone(parsed["ps5_power_watts"])
        self.assertIsNone(parsed["ps5_fan_duty_ratio"])
        self.assertEqual(parsed["ps5_game_running"], 0)

    def test_game_running_transition_is_detected(self):
        samples = [sample(100, game=1), sample(101, game=1),
                   sample(102, game=0)]
        fault = fr.infer_fault(samples, [], [])
        self.assertIsNotNone(fault)
        self.assertEqual(fault["kind"], "game_running_stop")
        self.assertEqual(fault["at"], 102.0)

    def test_game_running_zero_at_start_is_not_a_fault(self):
        samples = [sample(100, game=0), sample(101, game=0)]
        self.assertIsNone(fr.infer_fault(samples, [], []))

    def test_missing_game_sample_does_not_invent_a_stop(self):
        samples = [sample(100, game=1), sample(101, game=None),
                   sample(102, game=1)]
        self.assertIsNone(fr.infer_fault(samples, [], []))

    def test_fault_line_matching(self):
        self.assertEqual(
            fr.match_fault_line("# exception: 0xA0D0C005 "
                                "(GPU_FAULT_PAGE_FAULT_ASYNC)"),
            "0xa0d0c005")
        self.assertEqual(fr.match_fault_line("kernel: Unmapped page access"),
                         "unmapped_page_access")
        self.assertEqual(
            fr.match_fault_line("gc_check_gc_busy_with_block timed out"),
            "gc_check_gc_busy_with_block")
        self.assertIsNone(fr.match_fault_line("# exception: 0xa0d0c00c"))
        self.assertIsNone(fr.match_fault_line("everything is fine"))

    def test_bracket_window_is_inclusive_on_both_edges(self):
        samples = [sample(t) for t in (69, 70, 99, 100, 101, 129, 130, 131)]
        before = fr.window_before(samples, 100, 30)
        self.assertEqual([s["epoch"] for s in before],
                         [70.0, 99.0, 100.0])
        bracket = fr.bracket_window(samples, 100, 30)
        self.assertEqual([s["epoch"] for s in bracket],
                         [70.0, 99.0, 100.0, 101.0, 129.0, 130.0])

    def test_trend_arithmetic(self):
        points = [(float(i), 100.0 - i) for i in range(10)]
        self.assertAlmostEqual(fr.linear_slope(points), -1.0)
        self.assertAlmostEqual(fr.mean([v for _, v in points]), 95.5)

    def test_clock_changes_and_peak_drop(self):
        samples = [
            sample(1, clocks={"gpu": 2230000000.0}),
            sample(2, clocks={"gpu": 2230000000.0}),
            sample(3, clocks={"gpu": 1800000000.0}),
            sample(4, clocks={"gpu": 1800000000.0}),
        ]
        changes = fr.clock_changes(samples, 1, 4)
        self.assertEqual(len(changes), 1)
        self.assertEqual(changes[0]["domain"], "gpu")
        self.assertAlmostEqual(changes[0]["pct"],
                               (1800000000.0 - 2230000000.0)
                               / 2230000000.0 * 100.0)
        drops = fr.clock_peak_drops(samples, 1, 4)
        self.assertEqual(len(drops), 1)
        self.assertEqual(fr.count_changed_domains(changes), 1)

    def test_parse_fault_details_never_uses_the_exception_as_a_va(self):
        details = fr.parse_fault_details([
            "# exception: 0xa0d0c005 (GPU_FAULT_PAGE_FAULT_ASYNC)",
            "# fault va=0x148f47a000 permission=0x5 "
            "raw=0x00141051 access=write",
            "# second: va: 0x20810000 permission: 0x3 raw: 0x00101031 "
            "read",
        ])
        self.assertEqual(len(details), 2)
        self.assertEqual(details[0]["va"], "0x148f47a000")
        self.assertEqual(details[0]["permission"], "0x5")
        self.assertEqual(details[0]["raw"], "0x00141051")
        self.assertEqual(details[0]["access"], "write")
        self.assertEqual(details[1]["va"], "0x20810000")
        self.assertEqual(details[1]["access"], "read")

    def test_parse_fault_details_reads_the_parenthesised_va(self):
        # The console writes "Protection fault addr(VA): 0x..."; the closing
        # paren must not stop the VA from being read (capture 203712).
        details = fr.parse_fault_details([
            "# reason: Unmapped page access, Protection fault addr(VA): "
            "0x000000000189c000",
            "Raw fault info:0x00101031",
        ])
        self.assertEqual(details[0]["va"], "0x000000000189c000")
        self.assertEqual(details[0]["raw"], "0x00101031")

    def test_parse_fault_details_merges_separate_label_lines(self):
        details = fr.parse_fault_details([
            "# fault va 0x43c900004000",
            "# permission 0x3",
            "# raw 0x00101031",
            "# read",
        ])
        self.assertEqual(len(details), 1)
        self.assertEqual(details[0]["va"], "0x43c900004000")
        self.assertEqual(details[0]["permission"], "0x3")
        self.assertEqual(details[0]["raw"], "0x00101031")
        self.assertEqual(details[0]["access"], "read")

    def test_hint_power_sag(self):
        samples = []
        for i in range(40):
            samples.append(sample(i, power=110.0 if i <= 29 else
                                  110.0 - (i - 29) * 2.0))
        analysis = fr.analyse(samples, 39.0, 0.0, 30.0, 10.0)
        self.assertTrue(analysis["power_sag"])
        self.assertEqual(analysis["hint"]["name"],
                         "power_sag_before_fault")

    def test_hint_flat_power_and_clocks(self):
        samples = [sample(i, power=110.0) for i in range(40)]
        analysis = fr.analyse(samples, 39.0, 0.0, 30.0, 10.0)
        self.assertTrue(analysis["flat_power"])
        self.assertTrue(analysis["flat_clocks"])
        self.assertEqual(analysis["hint"]["name"],
                         "flat_power_and_clocks")

    def test_hint_clock_drop(self):
        samples = []
        for i in range(40):
            clock = 2230000000.0 if i <= 34 else 1800000000.0
            samples.append(sample(i, power=110.0,
                                  clocks={"gpu": clock}))
        analysis = fr.analyse(samples, 39.0, 0.0, 30.0, 10.0)
        self.assertTrue(analysis["clock_drop"])
        self.assertEqual(analysis["hint"]["name"],
                         "clock_drop_before_fault")

    def test_hint_conflict_is_insufficient_evidence(self):
        samples = []
        for i in range(40):
            clock = 2230000000.0 if i <= 34 else 1800000000.0
            samples.append(sample(
                i, power=110.0 if i <= 29 else 110.0 - (i - 29) * 2.0,
                clocks={"gpu": clock}))
        analysis = fr.analyse(samples, 39.0, 0.0, 30.0, 10.0)
        self.assertTrue(analysis["power_sag"])
        self.assertTrue(analysis["clock_drop"])
        self.assertEqual(analysis["hint"]["name"],
                         "insufficient_evidence")

    def test_hint_fault_after_minutes_when_data_is_thin(self):
        samples = [sample(0, power=110.0, game=1),
                   sample(120, power=110.0, game=0)]
        analysis = fr.analyse(samples, 120.0, 0.0, 30.0, 10.0)
        self.assertFalse(analysis["data_sufficient"])
        self.assertEqual(analysis["hint"]["name"],
                         "fault_after_minutes")


class _MetricsHandler(BaseHTTPRequestHandler):
    def log_message(self, *_args):
        pass

    def do_GET(self):
        if self.path != "/metrics":
            self.send_error(404)
            return
        with self.server.lock:
            index = self.server.count
            self.server.count += 1
        if (self.server.fail_after is not None
                and index >= self.server.fail_after):
            self.send_error(503)
            return
        body = self.server.body_for(index).encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/plain; version=0.0.4")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def start_metrics_server(body_for, fail_after=None):
    server = ThreadingHTTPServer(("127.0.0.1", 0), _MetricsHandler)
    server.daemon_threads = True
    server.lock = threading.Lock()
    server.count = 0
    server.fail_after = fail_after
    server.body_for = body_for
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    return server, thread


def free_port():
    sock = socket.socket()
    sock.bind(("127.0.0.1", 0))
    port = sock.getsockname()[1]
    sock.close()
    return port


class FakeKlog(threading.Thread):
    """A one-connection :3232 stand-in; sends LINES then closes."""

    def __init__(self, lines):
        super().__init__(daemon=True)
        self.lines = lines
        self.sock = socket.socket()
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(1)
        self.port = self.sock.getsockname()[1]

    def run(self):
        try:
            connection, _ = self.sock.accept()
        except OSError:
            return
        with connection:
            for line in self.lines:
                connection.sendall(line.encode() + b"\n")
                time.sleep(0.02)
            time.sleep(0.3)
        try:
            self.sock.close()
        except OSError:
            pass


def run_recorder(*args, timeout=20):
    command = [sys.executable, str(SCRIPT)] + [str(arg) for arg in args]
    return subprocess.run(command, capture_output=True, text=True,
                          timeout=timeout)


def only_capture(out_dir):
    entries = [entry for entry in os.listdir(out_dir)
               if os.path.isdir(os.path.join(out_dir, entry))]
    if len(entries) != 1:
        raise AssertionError(f"expected one capture, found {entries}")
    return os.path.join(out_dir, entries[0])


def last_nonempty_line(text):
    lines = [line for line in text.splitlines() if line.strip()]
    return lines[-1] if lines else ""


class LivePathTests(unittest.TestCase):
    def test_exporter_unreachable_at_start_writes_nothing(self):
        port = free_port()
        with tempfile.TemporaryDirectory() as tmp:
            out = os.path.join(tmp, "captures")
            result = run_recorder(
                "--host", "127.0.0.1", "--metrics-port", port,
                "--klog-port", free_port(), "--out", out, "--seconds", "1",
                "--no-klog")
            self.assertEqual(result.returncode, 2, result.stderr)
            self.assertIn("exporter unreachable", result.stderr)
            self.assertIn("nothing recorded", result.stderr)
            self.assertFalse(
                os.path.exists(out) and os.listdir(out),
                "an unreachable exporter must not leave a bogus capture")

    def test_game_running_stop_is_a_clean_exit(self):
        """A title closing with no klog crash record is a run, not a fault (#68)."""
        def body(index):
            game = 1 if index < 3 else 0
            power = 110.0 if index < 3 else 88.0
            return metrics_text(power=power, game=game)

        server, thread = start_metrics_server(body)
        self.addCleanup(server.shutdown)
        self.addCleanup(server.server_close)
        with tempfile.TemporaryDirectory() as tmp:
            result = run_recorder(
                "--host", "127.0.0.1",
                "--metrics-port", server.server_address[1],
                "--klog-port", free_port(), "--out", tmp,
                "--seconds", "3", "--interval", "0.05",
                "--post-fault", "0.1", "--bracket", "2",
                "--unreachable-grace", "0.2", "--no-klog")
            self.assertEqual(result.returncode, 0, result.stderr)
            capture = only_capture(tmp)
            with open(os.path.join(capture, "report.txt"),
                      encoding="utf-8") as handle:
                report = handle.read()
            # No fault is claimed, and the run is only ended by the deadline.
            self.assertNotIn("kind=game_running_stop", report)
            self.assertIn("observed=no", report)
            self.assertIn("reason=run deadline reached", report)
            self.assertTrue(last_nonempty_line(report).startswith(
                "fault=none"), last_nonempty_line(report))
            # The exit is recorded, with the run's own figures.
            with open(os.path.join(capture, "timeline.jsonl"),
                      encoding="utf-8") as handle:
                timeline = handle.read()
            self.assertIn('"event":"title_exit"', timeline)
            self.assertIn('"power_mean"', timeline)
            self.assertIn("still recording", result.stderr)

    def test_exit_on_title_exit_flag_keeps_the_old_stop(self):
        """--exit-on-title-exit restores the pre-#68 one-shot behaviour."""
        def body(index):
            game = 1 if index < 3 else 0
            power = 110.0 if index < 3 else 88.0
            return metrics_text(power=power, game=game)

        server, thread = start_metrics_server(body)
        self.addCleanup(server.shutdown)
        self.addCleanup(server.server_close)
        with tempfile.TemporaryDirectory() as tmp:
            result = run_recorder(
                "--host", "127.0.0.1",
                "--metrics-port", server.server_address[1],
                "--klog-port", free_port(), "--out", tmp,
                "--seconds", "3", "--interval", "0.05",
                "--post-fault", "0.1", "--bracket", "2",
                "--unreachable-grace", "0.2", "--no-klog",
                "--exit-on-title-exit")
            self.assertEqual(result.returncode, 0, result.stderr)
            capture = only_capture(tmp)
            with open(os.path.join(capture, "report.txt"),
                      encoding="utf-8") as handle:
                report = handle.read()
            self.assertIn("kind=game_running_stop", report)
            self.assertTrue(last_nonempty_line(report).startswith(
                "fault=game_running_stop code=game_running_1_to_0 "))

    def test_console_unreachable_mid_run(self):
        def body(_index):
            return metrics_text(power=110.0, game=1)

        server, thread = start_metrics_server(body, fail_after=2)
        self.addCleanup(server.shutdown)
        self.addCleanup(server.server_close)
        with tempfile.TemporaryDirectory() as tmp:
            result = run_recorder(
                "--host", "127.0.0.1",
                "--metrics-port", server.server_address[1],
                "--klog-port", free_port(), "--out", tmp,
                "--seconds", "3", "--interval", "0.05",
                "--unreachable-grace", "0.05", "--post-fault", "0.05",
                "--bracket", "2", "--no-klog")
            self.assertEqual(result.returncode, 4, result.stderr)
            capture = only_capture(tmp)
            with open(os.path.join(capture, "report.txt"),
                      encoding="utf-8") as handle:
                report = handle.read()
            self.assertIn("kind=console_unreachable", report)
            self.assertIn("fault=console_unreachable", report)
            self.assertNotIn("kind=klog_match", report)
            with open(os.path.join(capture, "timeline.jsonl"),
                      encoding="utf-8") as handle:
                events = [json.loads(line) for line in handle
                          if '"event"' in line]
            self.assertTrue(any(event.get("event") == "console_unreachable"
                                for event in events))

    def test_klog_fault_line_capture(self):
        def body(_index):
            return metrics_text(power=110.0, game=1)

        server, _thread = start_metrics_server(body)
        self.addCleanup(server.shutdown)
        self.addCleanup(server.server_close)
        klog = FakeKlog([
            "# exception: 0xa0d0c005 (GPU_FAULT_PAGE_FAULT_ASYNC)",
            "# fault va=0x43c900004000 permission=0x3 "
            "raw=0x00101031 access=read",
        ])
        klog.start()
        self.addCleanup(lambda: klog.sock.close())
        with tempfile.TemporaryDirectory() as tmp:
            result = run_recorder(
                "--host", "127.0.0.1",
                "--metrics-port", server.server_address[1],
                "--klog-port", klog.port, "--out", tmp,
                "--seconds", "3", "--interval", "0.05",
                "--post-fault", "0.2", "--bracket", "2")
            self.assertEqual(result.returncode, 0, result.stderr)
            capture = only_capture(tmp)
            with open(os.path.join(capture, "report.txt"),
                      encoding="utf-8") as handle:
                report = handle.read()
            self.assertIn("kind=klog_match", report)
            self.assertIn("code=0xa0d0c005", report)
            self.assertIn("va=0x43c900004000 permission=0x3 "
                          "raw=0x00101031 access=read", report)
            self.assertIn("clocks", report)

    def test_deadline_without_a_fault_writes_no_false_report(self):
        def body(_index):
            return metrics_text(power=110.0, game=1)

        server, _thread = start_metrics_server(body)
        self.addCleanup(server.shutdown)
        self.addCleanup(server.server_close)
        with tempfile.TemporaryDirectory() as tmp:
            result = run_recorder(
                "--host", "127.0.0.1",
                "--metrics-port", server.server_address[1],
                "--klog-port", free_port(), "--out", tmp,
                "--seconds", "0.3", "--interval", "0.05",
                "--bracket", "2", "--no-klog")
            self.assertEqual(result.returncode, 0, result.stderr)
            capture = only_capture(tmp)
            with open(os.path.join(capture, "report.txt"),
                      encoding="utf-8") as handle:
                report = handle.read()
            self.assertIn("observed=no", report)
            self.assertNotIn("observed=yes", report)
            self.assertTrue(last_nonempty_line(report).startswith(
                "fault=none code=none "))

    def test_ctrl_c_without_a_fault_still_writes_a_capture(self):
        def body(_index):
            return metrics_text(power=110.0, game=1)

        server, _thread = start_metrics_server(body)
        self.addCleanup(server.shutdown)
        self.addCleanup(server.server_close)
        with tempfile.TemporaryDirectory() as tmp:
            command = [
                sys.executable, str(SCRIPT), "--host", "127.0.0.1",
                "--metrics-port", str(server.server_address[1]),
                "--klog-port", str(free_port()), "--out", tmp,
                "--seconds", "10", "--interval", "0.05",
                "--bracket", "2", "--no-klog",
            ]
            process = subprocess.Popen(command, stdout=subprocess.PIPE,
                                       stderr=subprocess.PIPE, text=True)
            try:
                deadline = time.time() + 5
                capture = None
                while time.time() < deadline:
                    entries = [entry for entry in os.listdir(tmp)
                               if entry.startswith("fault-")]
                    if entries:
                        capture = os.path.join(tmp, entries[0])
                        break
                    time.sleep(0.05)
                self.assertIsNotNone(capture,
                                     "recorder did not create a capture dir")
                process.send_signal(signal.SIGINT)
                stdout, stderr = process.communicate(timeout=10)
            finally:
                if process.poll() is None:
                    process.kill()
                    process.communicate()
            self.assertEqual(process.returncode, 130, stderr)
            report_path = os.path.join(capture, "report.txt")
            self.assertTrue(os.path.isfile(report_path))
            with open(report_path, encoding="utf-8") as handle:
                report = handle.read()
            self.assertIn("observed=no", report)
            self.assertIn("reason=SIGINT", report)
            self.assertTrue(last_nonempty_line(report).startswith(
                "fault=none code=none "))
            self.assertIn("hint=none", stdout)


class SyntheticTimelineTests(unittest.TestCase):
    def write_capture(self, directory, base=1800000000.0):
        timeline = os.path.join(directory, "timeline.jsonl")
        with open(timeline, "w", encoding="utf-8") as handle:
            for i in range(131):
                if i <= 110:
                    power = 110.0
                else:
                    power = 110.0 - (110.0 - 88.0) * (i - 110) / 10.0
                record = {
                    "ts": fr.iso_utc(base + i),
                    "epoch": base + i,
                    "ps5_power_watts": power,
                    "ps5_temperature_celsius": {
                        "cpu": 50.0 + i * 0.01,
                        "soc0": 49.0,
                        "soc15": 51.0,
                    },
                    "ps5_soc_clock_hertz": {
                        "gpu": 2230000000.0,
                        "cpu": 3500000000.0,
                    },
                    "ps5_fan_duty_ratio": 1.0,
                    "ps5_cpu_usage_ratio": 0.4,
                    "ps5_game_running": 1 if i < 120 else 0,
                }
                handle.write(json.dumps(record) + "\n")
        klog = os.path.join(directory, "klog.log")
        with open(klog, "w", encoding="utf-8") as handle:
            handle.write(
                fr.iso_utc(base + 121) +
                " # exception: 0xa0d0c005 (GPU_FAULT_PAGE_FAULT_ASYNC)\n")
            handle.write(
                fr.iso_utc(base + 121.001) +
                " # fault va=0x148f47a000 permission=0x5 "
                "raw=0x00141051 access=write\n")
        return timeline

    def test_synthetic_power_sag_at_t120(self):
        with tempfile.TemporaryDirectory() as tmp:
            timeline = self.write_capture(tmp)
            result = run_recorder("--replay", timeline,
                                  "--host", "127.0.0.1")
            self.assertEqual(result.returncode, 0, result.stderr)
            with open(os.path.join(tmp, "report.txt"),
                      encoding="utf-8") as handle:
                report = handle.read()
            self.assertIn("kind=game_running_stop", report)
            self.assertIn("epoch=1800000120.000", report)
            self.assertIn("bracket=2027-01-15T08:01:30.000Z .. "
                          "2027-01-15T08:02:30.000Z", report)
            self.assertIn("hint=power_sag_before_fault", report)
            self.assertIn("va=0x148f47a000 permission=0x5 "
                          "raw=0x00141051 access=write", report)
            machine = last_nonempty_line(report)
            self.assertEqual(
                machine,
                "fault=game_running_stop code=game_running_1_to_0 "
                "va=0x148f47a000 power_at_fault=88.000 "
                "power_min_10s=88.000 temp_slope=+0.010 clocks_changed=0")


if __name__ == "__main__":
    unittest.main(verbosity=2)
