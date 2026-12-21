#!/usr/bin/env python3
"""Exercise UEFI boot-menu keyboard navigation through QEMU's QMP interface."""

import argparse
import json
import os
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


def send_qmp_command(stream, name, arguments=None, command_id=1):
    request = {"execute": name, "id": command_id}
    if arguments is not None:
        request["arguments"] = arguments
    stream.write(json.dumps(request).encode("utf-8") + b"\r\n")
    stream.flush()
    return read_qmp_reply(stream, command_id)


def wait_for_file_text(path, needle, timeout, process):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if path.exists() and needle in path.read_text(errors="replace"):
            return
        if process.poll() is not None:
            raise RuntimeError(f"QEMU exited early with status {process.returncode}")
        time.sleep(0.05)
    raise RuntimeError(f"Timed out waiting for UEFI debug marker: {needle}")


def wait_for_count(path, needle, count, timeout, process):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if path.exists() and path.read_text(errors="replace").count(needle) >= count:
            return
        if process.poll() is not None:
            raise RuntimeError(f"QEMU exited early with status {process.returncode}")
        time.sleep(0.05)
    raise RuntimeError(f"Timed out waiting for UEFI debug marker #{count}: {needle}")


def press(stream, key, command_id):
    send_qmp_command(
        stream, "send-key",
        {"keys": [{"type": "qcode", "data": key}], "hold-time": 120},
        command_id=command_id,
    )
    time.sleep(0.15)
    return command_id + 1


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--ovmf-code", required=True)
    parser.add_argument("--ovmf-vars", required=True)
    parser.add_argument("--esp", required=True)
    parser.add_argument("--debug-log", required=True)
    parser.add_argument(
        "--scenario", choices=("power-off", "recovery"), default="power-off",
        help="power-off: menu without a configuration (3 items), pick Shut down. "
             "recovery: shipped starstruck.conf, pick Recovery (not installed "
             "yet), expect the menu back with a message, then pick Shut down.")
    args = parser.parse_args()

    debug_log = Path(args.debug_log)
    debug_log.unlink(missing_ok=True)

    with tempfile.TemporaryDirectory(prefix="starstruck-qmp-") as temp_dir:
        qmp_path = str(Path(temp_dir) / "qmp.sock")
        command = [
            "qemu-system-x86_64",
            "-machine", "q35",
            "-m", "256",
            "-drive", f"if=pflash,format=raw,readonly=on,file={args.ovmf_code}",
            "-drive", f"if=pflash,format=raw,file={args.ovmf_vars}",
            "-drive", f"format=raw,file={args.esp}",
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
                    send_qmp_command(stream, "qmp_capabilities", command_id=1)
                    wait_for_file_text(
                        debug_log,
                        "STARSTRUCK UEFI: boot menu displayed",
                        10,
                        process,
                    )

                    if args.scenario == "power-off":
                        # Two Down presses select the third item (Shut down).
                        # Enter invokes ResetSystem(EfiResetShutdown) inside
                        # the disposable VM.
                        command_id = press(stream, "down", 2)
                        command_id = press(stream, "down", command_id)
                        press(stream, "ret", command_id)
                    else:
                        # Items: Start StarstruckOS, Recovery, Restart, Shut down.
                        # Down stops the countdown and selects Recovery.
                        command_id = press(stream, "down", 2)
                        command_id = press(stream, "ret", command_id)
                        wait_for_count(
                            debug_log,
                            "STARSTRUCK UEFI: boot menu displayed",
                            2, 10, process,
                        )
                        # Back at the menu with the first item selected:
                        # three Down presses reach Shut down.
                        for _ in range(3):
                            command_id = press(stream, "down", command_id)
                        press(stream, "ret", command_id)

                try:
                    return_code = process.wait(timeout=8)
                except subprocess.TimeoutExpired as exc:
                    raise RuntimeError("QEMU did not shut down after the power-off menu action") from exc

                output = debug_log.read_text(errors="replace") if debug_log.exists() else ""
                expected = ["STARSTRUCK UEFI: power-off entry selected"]
                if args.scenario == "recovery":
                    expected = [
                        "STARSTRUCK UEFI: boot menu lists 2 start entries",
                        "STARSTRUCK UEFI: boot menu countdown stopped by a key press",
                        "STARSTRUCK UEFI: start entry selected: Recovery",
                        "STARSTRUCK UEFI: chosen entry did not start; back to the boot menu",
                    ] + expected
                for marker in expected:
                    if marker not in output:
                        raise RuntimeError(
                            f"Missing debug marker: {marker}. "
                            f"QEMU exit status: {return_code}. Debug log:\n{output}"
                        )
                if "ExitBootServices succeeded" in output:
                    raise RuntimeError(
                        "A kernel was started although Shut down was chosen. "
                        f"Debug log:\n{output}"
                    )
                print(f"QEMU/OVMF UEFI keyboard navigation test passed ({args.scenario}).")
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
        print(f"UEFI keyboard test failed: {error}", file=sys.stderr)
        raise SystemExit(1)
