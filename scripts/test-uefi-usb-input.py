#!/usr/bin/env python3
"""Check that a USB key press and a USB mouse move reach the kernel's input queues.

QEMU runs with an xHCI controller, a USB keyboard and a USB mouse (no PS/2
input is sent). Once the desktop session is up, QMP presses a key and moves
the mouse, and the kernel's debug log must show both arriving through the USB
driver (docs/architecture/usb.md). The kernel logs which key arrived only
because this is a QEMU test run (`opt/starstruck/selftest`).
"""

import argparse
import json
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path


def read_qmp_reply(stream, expected_id):
    while True:
        line = stream.readline()
        if not line:
            raise RuntimeError("QMP closed before replying to a command")
        message = json.loads(line)
        if message.get("id") == expected_id:
            if "error" in message:
                raise RuntimeError(f"QMP command failed: {message['error']}")
            return message


def send_qmp_command(stream, name, arguments, command_id):
    request = {"execute": name, "id": command_id}
    if arguments is not None:
        request["arguments"] = arguments
    stream.write(json.dumps(request).encode("utf-8") + b"\r\n")
    stream.flush()
    return read_qmp_reply(stream, command_id)


def log_text(path):
    return path.read_text(errors="replace") if path.exists() else ""


def wait_for_text(path, needle, timeout, process):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if needle in log_text(path):
            return True
        if process.poll() is not None:
            raise RuntimeError(f"QEMU exited early with status {process.returncode}")
        time.sleep(0.05)
    return False


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--ovmf-code", required=True)
    parser.add_argument("--ovmf-vars", required=True)
    parser.add_argument("--esp", required=True)
    parser.add_argument("--debug-log", required=True)
    args = parser.parse_args()

    debug_log = Path(args.debug_log)
    debug_log.unlink(missing_ok=True)

    with tempfile.TemporaryDirectory(prefix="starstruck-usb-qmp-") as temp_dir:
        qmp_path = str(Path(temp_dir) / "qmp.sock")
        command = [
            "qemu-system-x86_64",
            "-cpu", "max",
            "-machine", "q35",
            "-m", "256",
            "-drive", f"if=pflash,format=raw,readonly=on,file={args.ovmf_code}",
            "-drive", f"if=pflash,format=raw,file={args.ovmf_vars}",
            "-drive", f"format=raw,file={args.esp}",
            "-fw_cfg", "name=opt/starstruck/selftest,string=1",
            "-device", "qemu-xhci,id=xhci",
            "-device", "usb-kbd,bus=xhci.0",
            "-device", "usb-mouse,bus=xhci.0",
            "-display", "none",
            "-serial", "none",
            "-monitor", "none",
            "-debugcon", f"file:{debug_log}",
            "-global", "isa-debugcon.iobase=0xe9",
            "-qmp", f"unix:{qmp_path},server=on,wait=off",
            "-no-reboot",
        ]
        with subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE) as process:
            try:
                deadline = time.monotonic() + 10
                connection = None
                while time.monotonic() < deadline:
                    if process.poll() is not None:
                        raise RuntimeError(f"QEMU exited before QMP became available: {process.returncode}")
                    try:
                        connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                        connection.connect(qmp_path)
                        break
                    except (FileNotFoundError, ConnectionRefusedError):
                        if connection is not None:
                            connection.close()
                        connection = None
                        time.sleep(0.05)
                if connection is None:
                    raise RuntimeError("Timed out waiting for QMP socket")

                with connection, connection.makefile("rwb", buffering=0) as stream:
                    greeting = stream.readline()
                    if not greeting or "QMP" not in json.loads(greeting):
                        raise RuntimeError("QMP greeting was missing or malformed")
                    send_qmp_command(stream, "qmp_capabilities", None, 1)
                    if not wait_for_text(
                        debug_log, "STARSTRUCKOS: cooperative desktop scheduler active", 30, process
                    ):
                        raise RuntimeError("The desktop session did not start:\n" + log_text(debug_log))
                    for needle in (
                        "STARSTRUCKOS: USB controller started:",
                        "STARSTRUCKOS: USB port",
                    ):
                        if needle not in log_text(debug_log):
                            raise RuntimeError(f"Missing '{needle}' in the debug log:\n" + log_text(debug_log))

                    key_marker = (
                        "STARSTRUCKOS: QEMU test run: USB keyboard key reached the keyboard queue: "
                        "set-1 code 0x1E"
                    )
                    move_marker = "STARSTRUCKOS: QEMU test run: USB mouse move reached the pointer queue: x "
                    command_id = 2
                    # Press 'a' (Set-1 0x1E); try a few times in case the
                    # first press lands before the idle loop polls.
                    for _ in range(5):
                        send_qmp_command(
                            stream,
                            "send-key",
                            {"keys": [{"type": "qcode", "data": "a"}], "hold-time": 100},
                            command_id,
                        )
                        command_id += 1
                        if wait_for_text(debug_log, key_marker, 2, process):
                            break
                    else:
                        raise RuntimeError("The USB key press never reached the keyboard queue:\n" + log_text(debug_log))

                    for _ in range(10):
                        send_qmp_command(
                            stream,
                            "input-send-event",
                            {
                                "events": [
                                    {"type": "rel", "data": {"axis": "x", "value": 10}},
                                    {"type": "rel", "data": {"axis": "y", "value": 5}},
                                ]
                            },
                            command_id,
                        )
                        command_id += 1
                        if wait_for_text(debug_log, move_marker, 1, process):
                            break
                    else:
                        raise RuntimeError("The USB mouse move never reached the pointer queue:\n" + log_text(debug_log))

                output = log_text(debug_log)
                for line in output.splitlines():
                    if "USB" in line:
                        print(line)
                print("QEMU USB keyboard and mouse input test passed.")
                return 0
            finally:
                if process.poll() is None:
                    process.terminate()
                    try:
                        process.wait(timeout=3)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait()


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Exception as error:
        print(f"UEFI USB input test failed: {error}", file=sys.stderr)
        raise SystemExit(1)
