#!/usr/bin/env python3
"""
ESP32Craft Hardware Monitor & Benchmark Tool

Meets overnight goal requirements:
- Reliable serial connection with DTR/RTS handling
- Timestamped capture + persistent raw logs
- Structured machine-readable event logs (JSONL)
- Command logging (what was sent, when)
- Connection error / disconnection handling with bounded retries
- Meshing-state awareness ('m' is toggle, not setter)
- Benchmark session support (repeatable, comparable)
- Log preservation between experiment iterations
"""

import serial
import time
import sys
import os
import json
import argparse
import signal
from datetime import datetime
from pathlib import Path
from typing import Optional, List, Dict, Any

# ─── Configuration ────────────────────────────────────────────────────────

DEFAULT_PORT = "/dev/ttyACM0"
DEFAULT_BAUD = 115200
DEFAULT_CAPTURE_SECONDS = 60
MAX_RECONNECT_ATTEMPTS = 3
RECONNECT_DELAY = 2.0
LOG_FLUSH_INTERVAL = 5.0  # seconds

# ─── Data Structures ──────────────────────────────────────────────────────

class EventLogger:
    """Structured JSONL event logger with automatic flushing."""
    
    def __init__(self, log_dir: Path, session_id: str):
        self.log_dir = log_dir
        self.session_id = session_id
        self.raw_log_path = log_dir / f"{session_id}_raw.log"
        self.event_log_path = log_dir / f"{session_id}_events.jsonl"
        self.raw_fp = open(self.raw_log_path, "w", buffering=1)  # line-buffered
        self.event_fp = open(self.event_log_path, "w", buffering=1)
        self.last_flush = time.time()
        self._log_event("session_start", {
            "session_id": session_id,
            "timestamp": datetime.now().isoformat(),
            "port": DEFAULT_PORT,
            "baud": DEFAULT_BAUD,
        })
    
    def _log_event(self, event_type: str, data: Dict[str, Any]):
        event = {
            "session_id": self.session_id,
            "timestamp": datetime.now().isoformat(),
            "event_type": event_type,
            "data": data,
        }
        self.event_fp.write(json.dumps(event) + "\n")
        self._maybe_flush()
    
    def log_raw(self, data: str, direction: str = "rx"):
        """Log raw serial data with timestamp."""
        ts = datetime.now().isoformat()
        self.raw_fp.write(f"[{ts}] {direction}: {data}")
        self._maybe_flush()
    
    def log_command(self, cmd: str, description: str = ""):
        """Log a command sent to the device."""
        self._log_event("command_sent", {
            "command": cmd,
            "description": description,
        })
        self.log_raw(f"CMD: {cmd} ({description})\n", "tx")
    
    def log_connection(self, status: str, details: str = ""):
        """Log connection state changes."""
        self._log_event("connection", {"status": status, "details": details})
    
    def log_mode_change(self, mode: str, verified: bool):
        """Log render mode state."""
        self._log_event("mode_change", {"mode": mode, "verified": verified})
    
    def log_capture_complete(self, duration: float, frames_estimated: int):
        """Log capture session completion."""
        self._log_event("capture_complete", {
            "duration_seconds": duration,
            "frames_estimated": frames_estimated,
        })
    
    def log_error(self, error: str, fatal: bool = False):
        """Log an error."""
        self._log_event("error", {"message": error, "fatal": fatal})
    
    def _maybe_flush(self):
        if time.time() - self.last_flush > LOG_FLUSH_INTERVAL:
            self.raw_fp.flush()
            self.event_fp.flush()
            self.last_flush = time.time()
    
    def close(self):
        self._log_event("session_end", {"timestamp": datetime.now().isoformat()})
        self.raw_fp.close()
        self.event_fp.close()


class ESP32Monitor:
    """Main monitor class handling serial connection and benchmark sessions."""
    
    def __init__(self, port: str = DEFAULT_PORT, baud: int = DEFAULT_BAUD, log_dir: str = "overnight/logs"):
        self.port = port
        self.baud = baud
        self.log_dir = Path(log_dir)
        self.log_dir.mkdir(parents=True, exist_ok=True)
        self.ser: Optional[serial.Serial] = None
        self.logger: Optional[EventLogger] = None
        self.session_id: str = ""
        self.running = False
        self._shutdown = False
        
        # Signal handlers for clean shutdown
        signal.signal(signal.SIGINT, self._signal_handler)
        signal.signal(signal.SIGTERM, self._signal_handler)
    
    def _signal_handler(self, signum, frame):
        print(f"\nReceived signal {signum}, shutting down gracefully...")
        self._shutdown = True
        if self.running:
            self.running = False
    
    def connect(self, attempt: int = 1) -> bool:
        """Establish serial connection with DTR/RTS handling."""
        if attempt > MAX_RECONNECT_ATTEMPTS:
            print(f"Max reconnect attempts ({MAX_RECONNECT_ATTEMPTS}) reached")
            return False
        
        try:
            # Configure serial with DTR/RTS low before opening (prevents ESP32 reset)
            self.ser = serial.Serial()
            self.ser.port = self.port
            self.ser.baudrate = self.baud
            self.ser.timeout = 0.1  # Short timeout for responsive reading
            self.ser.dtr = False
            self.ser.rts = False
            self.ser.open()
            
            # Optional: hardware reset sequence (commented out by default)
            # self.ser.rts = True
            # time.sleep(0.1)
            # self.ser.rts = False
            # time.sleep(0.5)
            
            self.ser.reset_input_buffer()
            self.ser.reset_output_buffer()
            
            if self.logger:
                self.logger.log_connection("connected", f"attempt={attempt}")
            print(f"Connected to {self.port} @ {self.baud} baud")
            return True
            
        except serial.SerialException as e:
            print(f"Connection attempt {attempt} failed: {e}")
            if self.logger:
                self.logger.log_connection("failed", f"attempt={attempt}, error={e}")
            time.sleep(RECONNECT_DELAY)
            return self.connect(attempt + 1)
    
    def disconnect(self):
        """Clean disconnection."""
        if self.ser and self.ser.is_open:
            self.ser.close()
        if self.logger:
            self.logger.log_connection("disconnected")
            self.logger.close()
        print("Disconnected")
    
    def send_command(self, cmd: str, description: str = "", wait: float = 0.1):
        """Send a command byte to the ESP32."""
        if not self.ser or not self.ser.is_open:
            raise RuntimeError("Serial port not open")
        
        self.ser.write(cmd.encode())
        self.ser.flush()
        if self.logger:
            self.logger.log_command(cmd, description)
        time.sleep(wait)
    
    def read_available(self) -> List[str]:
        """Read all available lines from serial."""
        lines = []
        while self.ser and self.ser.in_waiting:
            try:
                line = self.ser.readline()
                if line:
                    decoded = line.decode("utf-8", errors="replace")
                    lines.append(decoded)
                    if self.logger:
                        self.logger.log_raw(decoded, "rx")
            except UnicodeDecodeError:
                pass
        return lines
    
    def wait_for_mode_confirmation(self, expected_mode: str, timeout: float = 5.0) -> bool:
        """Wait for firmware to confirm render mode change."""
        start = time.time()
        while time.time() - start < timeout and not self._shutdown:
            lines = self.read_available()
            for line in lines:
                print(line, end="", flush=True)
                if f"Render mode: {expected_mode}" in line:
                    if self.logger:
                        self.logger.log_mode_change(expected_mode, True)
                    return True
            time.sleep(0.05)
        if self.logger:
            self.logger.log_mode_change(expected_mode, False)
        return False
    
    def get_current_mode(self, timeout: float = 3.0) -> Optional[str]:
        """Query current render mode from firmware output.
        Firmware prints "Render mode: LEGACY|GREEDY" at boot and on 'm' toggle."""
        start = time.time()
        while time.time() - start < timeout and not self._shutdown:
            lines = self.read_available()
            for line in lines:
                print(line, end="", flush=True)
                if "Render mode: LEGACY" in line:
                    return "LEGACY"
                if "Render mode: GREEDY" in line:
                    return "GREEDY"
            time.sleep(0.05)
        return None
    
    def establish_mode(self, target_mode: str) -> Optional[str]:
        """Establish current mode by toggling until we get confirmation.
        Since 'm' toggles and prints 'Render mode: X', we send 'm' and 
        detect which mode we land in. Returns the confirmed mode."""
        print(f"Establishing mode (target: {target_mode})...")
        
        # Send 'm' and wait for mode confirmation
        self.send_command("m", "Toggle to detect current mode")
        
        start = time.time()
        while time.time() - start < 5.0 and not self._shutdown:
            lines = self.read_available()
            for line in lines:
                print(line, end="", flush=True)
                if "Render mode: LEGACY" in line:
                    print("Detected mode after toggle: LEGACY")
                    return "LEGACY"
                if "Render mode: GREEDY" in line:
                    print("Detected mode after toggle: GREEDY")
                    return "GREEDY"
            time.sleep(0.05)
        return None
    
    def ensure_mode(self, target_mode: str, current_mode: Optional[str] = None) -> bool:
        """Ensure we're in the target mode by toggling from a known state.
        Args:
            target_mode: "LEGACY" or "GREEDY"
            current_mode: Known current mode (from establish_mode or previous toggle).
        """
        if current_mode == target_mode:
            print(f"Already in {target_mode} mode (tracked)")
            return True
        
        # Need to toggle
        print(f"Current mode: {current_mode}, target: {target_mode} -> toggling")
        self.send_command("m", f"Toggle to {target_mode}")
        return self.wait_for_mode_confirmation(target_mode)
    
    def capture_session(self, duration: float, label: str) -> Dict[str, Any]:
        """Capture serial output for a benchmark session."""
        print(f"\n=== Starting capture: {label} ({duration}s) ===")
        start_time = time.time()
        frame_count = 0
        timing_lines = []
        
        if self.logger:
            self.logger._log_event("capture_start", {"label": label, "duration": duration})
        
        while time.time() - start_time < duration and not self._shutdown:
            lines = self.read_available()
            for line in lines:
                print(line, end="", flush=True)
                # Count timing log frames (printed every 60 frames)
                if "timing:" in line and "clear" in line and "frame" in line:
                    frame_count += 60  # Each log = 60 frames
                # Also capture greedy_mesh logs
                if "greedy_mesh:" in line and "quads=" in line:
                    timing_lines.append(line.strip())
        
        elapsed = time.time() - start_time
        result = {
            "label": label,
            "duration_seconds": elapsed,
            "frames_estimated": frame_count,
            "timing_samples": timing_lines,
        }
        
        if self.logger:
            self.logger.log_capture_complete(elapsed, frame_count)
        
        print(f"\n=== Capture complete: {label} ({elapsed:.1f}s, ~{frame_count} frames) ===")
        return result
    
    def run_benchmark(self, capture_seconds: int = DEFAULT_CAPTURE_SECONDS) -> Dict[str, Any]:
        """Run a complete benchmark: LEGACY baseline → GREEDY comparison."""
        self.session_id = f"EXP-{datetime.now().strftime('%Y%m%d-%H%M%S')}"
        self.logger = EventLogger(self.log_dir, self.session_id)
        
        print(f"\n{'='*60}")
        print(f"Benchmark Session: {self.session_id}")
        print(f"Logs: {self.log_dir}/{self.session_id}_*.log")
        print(f"{'='*60}\n")
        
        if not self.connect():
            return {"error": "Failed to connect"}
        
        self.running = True
        results = {"session_id": self.session_id, "captures": []}
        
        try:
            # Wait for firmware to settle after connection
            print("Waiting for firmware boot...")
            time.sleep(2)
            self.read_available()  # Drain initial output
            
            # Establish ground truth by toggling once and detecting result
            current_mode = self.establish_mode("LEGACY")
            if current_mode is None:
                print("ERROR: Could not establish mode")
                return {"error": "Mode detection failed"}
            
            # If we got GREEDY but want LEGACY, toggle again
            if current_mode == "GREEDY":
                print("Got GREEDY, toggling to LEGACY...")
                if not self.ensure_mode("LEGACY", current_mode):
                    print("WARNING: Could not confirm LEGACY mode, proceeding anyway")
                current_mode = "LEGACY"
            
            # ── LEGACY Baseline ─────────────────────────────────────────
            print("\n--- Capturing LEGACY baseline ---")
            legacy_result = self.capture_session(capture_seconds, "LEGACY")
            results["captures"].append({"mode": "LEGACY", **legacy_result})
            
            # Brief pause between modes
            time.sleep(1)
            
            # ── GREEDY Comparison ──────────────────────────────────────
            print("\n--- Switching to GREEDY mode ---")
            if not self.ensure_mode("GREEDY", current_mode):
                print("WARNING: Could not confirm GREEDY mode, proceeding anyway")
            current_mode = "GREEDY"
            
            greedy_result = self.capture_session(capture_seconds, "GREEDY")
            results["captures"].append({"mode": "GREEDY", **greedy_result})
            
            # ── Optional: Reference Rasteriser Validation ──────────────
            # Uncomment to test reference implementation
            # print("\n--- Switching to LEGACY for reference validation ---")
            # if self.ensure_mode("LEGACY"):
            #     ref_result = self.capture_session(30, "LEGACY_REFERENCE")
            #     results["captures"].append({"mode": "LEGACY_REFERENCE", **ref_result})
            
        except KeyboardInterrupt:
            print("\nInterrupted by user")
        except Exception as e:
            print(f"\nError during benchmark: {e}")
            if self.logger:
                self.logger.log_error(str(e), fatal=True)
            results["error"] = str(e)
        finally:
            self.running = False
            self.disconnect()
        
        # Save summary
        summary_path = self.log_dir / f"{self.session_id}_summary.json"
        with open(summary_path, "w") as f:
            json.dump(results, f, indent=2)
        
        print(f"\n{'='*60}")
        print(f"Session complete: {self.session_id}")
        print(f"Summary: {summary_path}")
        print(f"Raw log: {self.log_dir}/{self.session_id}_raw.log")
        print(f"Events:  {self.log_dir}/{self.session_id}_events.jsonl")
        print(f"{'='*60}\n")
        
        return results


def main():
    parser = argparse.ArgumentParser(description="ESP32Craft Hardware Monitor & Benchmark")
    parser.add_argument("-p", "--port", default=DEFAULT_PORT, help="Serial port")
    parser.add_argument("-b", "--baud", type=int, default=DEFAULT_BAUD, help="Baud rate")
    parser.add_argument("-t", "--time", type=int, default=DEFAULT_CAPTURE_SECONDS, help="Capture seconds per mode")
    parser.add_argument("--log-dir", default="overnight/logs", help="Log directory")
    parser.add_argument("--mode", choices=["LEGACY", "GREEDY"], help="Single mode capture (for testing)")
    parser.add_argument("--just-connect", action="store_true", help="Connect and monitor only (no benchmark)")
    args = parser.parse_args()
    
    monitor = ESP32Monitor(port=args.port, baud=args.baud, log_dir=args.log_dir)
    
    if args.just_connect:
        # Simple interactive monitor
        if not monitor.connect():
            sys.exit(1)
        monitor.session_id = f"MON-{datetime.now().strftime('%Y%m%d-%H%M%S')}"
        monitor.logger = EventLogger(monitor.log_dir, monitor.session_id)
        monitor.running = True
        print("Monitoring... Press Ctrl+C to exit")
        try:
            while monitor.running and not monitor._shutdown:
                lines = monitor.read_available()
                for line in lines:
                    print(line, end="", flush=True)
                time.sleep(0.01)
        except KeyboardInterrupt:
            pass
        finally:
            monitor.running = False
            monitor.disconnect()
    elif args.mode:
        # Single mode capture
        if not monitor.connect():
            sys.exit(1)
        monitor.session_id = f"EXP-{datetime.now().strftime('%Y%m%d-%H%M%S')}-{args.mode}"
        monitor.logger = EventLogger(monitor.log_dir, monitor.session_id)
        monitor.running = True
        try:
            time.sleep(1)
            if monitor.ensure_mode(args.mode):
                monitor.capture_session(args.time, args.mode)
        finally:
            monitor.running = False
            monitor.disconnect()
    else:
        # Full benchmark
        results = monitor.run_benchmark(capture_seconds=args.time)
        if "error" in results:
            sys.exit(1)


if __name__ == "__main__":
    main()