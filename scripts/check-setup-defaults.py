#!/usr/bin/env python3
"""Check the first-boot setup defaults file.

Fails if the file is malformed, has unknown, missing or duplicate keys, has
an out-of-range value, or turns on by default anything that can send data
off the machine or let Fyxa act. See docs/security/FIRST_BOOT_SETUP.md.

Usage:
    check-setup-defaults.py FILE      check a defaults file
    check-setup-defaults.py --self-test   run the checker's own tests
"""

import re
import sys

MAX_LINE = 256
MAX_LINES = 512
KEY_RE = re.compile(r"[A-Z][A-Z0-9_]{0,63}")
NAME_RE = re.compile(r"[a-z][a-z0-9-]{0,62}")


def boolean(value):
    if value not in ("0", "1"):
        raise ValueError("must be 0 or 1")


def int_range(low, high):
    def check(value):
        if not re.fullmatch(r"[0-9]{1,6}", value):
            raise ValueError("must be a whole number")
        number = int(value)
        if not low <= number <= high:
            raise ValueError(f"must be between {low} and {high}")
    return check


def one_of(*choices):
    def check(value):
        if value not in choices:
            raise ValueError("must be one of " + ", ".join(choices))
    return check


def host_name(value):
    if not NAME_RE.fullmatch(value):
        raise ValueError("must be a lowercase name of letters, digits and '-'")


SCHEMA = {
    "FORMAT_VERSION": one_of("1"),
    "LANGUAGE": one_of("from-install-media"),
    "KEYBOARD_LAYOUT": one_of("from-language"),
    "TIME_ZONE": one_of("UTC"),
    "NETWORK_TIME_SYNC": boolean,
    "NETWORK_CONNECT_DURING_SETUP": boolean,
    "COMPUTER_NAME": host_name,
    "PASSWORD_REQUIRED": boolean,
    "RECOVERY_CODE_PRESELECTED": boolean,
    "LOCATION_SERVICES": boolean,
    "DIAGNOSTIC_HISTORY_LOCAL": boolean,
    "DIAGNOSTIC_HISTORY_DAYS": int_range(1, 90),
    "TELEMETRY": boolean,
    "CRASH_REPORT_UPLOAD": boolean,
    "UPDATE_CHECK": boolean,
    "UPDATE_REMINDER_DAYS": int_range(1, 90),
    "UPDATE_AUTO_INSTALL": boolean,
    "UPDATE_RECOVERY_POINT": boolean,
    "FYXA_ENABLED": boolean,
    "FYXA_READ_SYSTEM_HEALTH": boolean,
    "FYXA_SUGGEST_FIXES": boolean,
    "FYXA_READ_FILES": boolean,
    "FYXA_AUTO_SAFE_FIXES": boolean,
    "FYXA_NETWORK": boolean,
    "FYXA_REMOTE_MODEL": boolean,
    "FYXA_RECOVERY_HELP": one_of("follow", "0"),
    "FYXA_IDLE_UNLOAD_MINUTES": int_range(1, 60),
}

# The privacy promise: anything that can send data off the machine, or let
# Fyxa act or see the owner's files, starts off.
MUST_BE_OFF = (
    "NETWORK_TIME_SYNC",
    "NETWORK_CONNECT_DURING_SETUP",
    "RECOVERY_CODE_PRESELECTED",
    "LOCATION_SERVICES",
    "DIAGNOSTIC_HISTORY_LOCAL",
    "TELEMETRY",
    "CRASH_REPORT_UPLOAD",
    "UPDATE_CHECK",
    "UPDATE_AUTO_INSTALL",
    "FYXA_ENABLED",
    "FYXA_READ_FILES",
    "FYXA_AUTO_SAFE_FIXES",
    "FYXA_NETWORK",
    "FYXA_REMOTE_MODEL",
)

# Safety settings that must stay on.
MUST_BE_ON = (
    "PASSWORD_REQUIRED",
    "UPDATE_RECOVERY_POINT",
)

# Fyxa permissions that are on in the list but do nothing until the owner
# turns Fyxa itself on (FYXA_ENABLED, which must default to off). Reading is
# free; acting is not.
ONLY_AFTER_FYXA_ON = (
    "FYXA_READ_SYSTEM_HEALTH",
    "FYXA_SUGGEST_FIXES",
)

# On/off settings and the code outside this file that keeps its own copy of
# the default. Each copy must have a host test that compares it with this
# file (see kernel/tests/setup_defaults_conf.h), so a default can't be changed
# in one place only.
C_MIRRORS = {
    "NETWORK_TIME_SYNC": "kernel/x86_64/settings_app.c (Privacy page)",
    "LOCATION_SERVICES": "kernel/x86_64/settings_app.c (Privacy page)",
    "DIAGNOSTIC_HISTORY_LOCAL": "kernel/x86_64/settings_app.c (Privacy page)",
    "CRASH_REPORT_UPLOAD": "kernel/x86_64/settings_app.c (Privacy page)",
    "PASSWORD_REQUIRED": "kernel/x86_64/settings_app.c (Accounts page)",
    "UPDATE_CHECK": "kernel/x86_64/update_source.c (Updates page)",
    "UPDATE_AUTO_INSTALL": "kernel/x86_64/update_source.c (Updates page)",
    "UPDATE_RECOVERY_POINT": "kernel/x86_64/update_source.c (Updates page)",
}


class DefaultsError(Exception):
    pass


def parse(text):
    lines = text.split("\n")
    if len(lines) > MAX_LINES:
        raise DefaultsError(f"more than {MAX_LINES} lines")
    values = {}
    for number, line in enumerate(lines, 1):
        where = f"line {number}"
        if len(line) > MAX_LINE:
            raise DefaultsError(f"{where}: longer than {MAX_LINE} characters")
        if any(ord(c) < 0x20 or ord(c) > 0x7E for c in line):
            raise DefaultsError(f"{where}: only printable ASCII is allowed")
        if line == "" or line.startswith("#"):
            continue
        if "=" not in line:
            raise DefaultsError(f"{where}: expected KEY=VALUE")
        key, value = line.split("=", 1)
        if not KEY_RE.fullmatch(key):
            raise DefaultsError(f"{where}: bad key {key!r}")
        if value != value.strip() or value == "":
            raise DefaultsError(f"{where}: {key} has an empty value or extra spaces")
        if key in values:
            raise DefaultsError(f"{where}: {key} is set twice")
        values[key] = value
    return values


def check_tables():
    """Every on/off setting must be sorted into exactly one group, so a new
    privacy switch can't be added without deciding that it starts off."""
    groups = (MUST_BE_OFF, MUST_BE_ON, ONLY_AFTER_FYXA_ON)
    for key, validate in SCHEMA.items():
        if validate is not boolean:
            continue
        count = sum(key in group for group in groups)
        if count != 1:
            raise DefaultsError(
                f"{key} is an on/off setting in {count} groups; put it in exactly "
                "one of MUST_BE_OFF, MUST_BE_ON or ONLY_AFTER_FYXA_ON"
            )
    for key in ONLY_AFTER_FYXA_ON:
        if "FYXA_ENABLED" not in MUST_BE_OFF:
            raise DefaultsError(f"{key} is only safe while FYXA_ENABLED defaults to off")
    for key in C_MIRRORS:
        if key not in SCHEMA:
            raise DefaultsError(f"C_MIRRORS names unknown key {key}")


def check(text):
    check_tables()
    values = parse(text)
    unknown = sorted(set(values) - set(SCHEMA))
    if unknown:
        raise DefaultsError("unknown keys: " + ", ".join(unknown))
    missing = sorted(set(SCHEMA) - set(values))
    if missing:
        raise DefaultsError("missing keys: " + ", ".join(missing))
    for key, validate in SCHEMA.items():
        try:
            validate(values[key])
        except ValueError as error:
            raise DefaultsError(f"{key} {error}") from None
    for key in MUST_BE_OFF:
        if values[key] != "0":
            raise DefaultsError(
                f"{key} must default to 0 (off): first-boot setup turns on "
                "nothing that sends data or lets Fyxa act"
            )
    for key in MUST_BE_ON:
        if values[key] != "1":
            raise DefaultsError(f"{key} must default to 1 (on)")
    return values


GOOD = "\n".join(
    ["FORMAT_VERSION=1", "LANGUAGE=from-install-media", "KEYBOARD_LAYOUT=from-language",
     "TIME_ZONE=UTC", "COMPUTER_NAME=starstruck",
     "DIAGNOSTIC_HISTORY_DAYS=14", "UPDATE_REMINDER_DAYS=30",
     "FYXA_RECOVERY_HELP=follow", "FYXA_IDLE_UNLOAD_MINUTES=5"]
    + [f"{key}=1" for key in ONLY_AFTER_FYXA_ON]
    + [f"{key}=0" for key in MUST_BE_OFF]
    + [f"{key}=1" for key in MUST_BE_ON]
) + "\n"


def with_line(key, value):
    """GOOD with KEY's line replaced (or removed when value is None)."""
    out = []
    for line in GOOD.split("\n"):
        if line.startswith(key + "="):
            if value is not None:
                out.append(f"{key}={value}")
        else:
            out.append(line)
    return "\n".join(out)


def self_test():
    failures = 0

    def expect_ok(name, text):
        nonlocal failures
        try:
            check(text)
        except DefaultsError as error:
            failures += 1
            print(f"FAIL {name}: rejected: {error}")

    def expect_error(name, text, fragment):
        nonlocal failures
        try:
            check(text)
        except DefaultsError as error:
            if fragment not in str(error):
                failures += 1
                print(f"FAIL {name}: wrong error: {error}")
            return
        failures += 1
        print(f"FAIL {name}: accepted bad input")

    expect_ok("good file", GOOD)
    expect_error("diagnostic history on", with_line("DIAGNOSTIC_HISTORY_LOCAL", "1"),
                 "must default to 0")
    # An on/off setting that nobody sorted into a group is refused.
    SCHEMA["NEW_PRIVACY_SWITCH"] = boolean
    try:
        expect_error("unsorted switch", GOOD + "NEW_PRIVACY_SWITCH=0\n", "exactly one of")
    finally:
        del SCHEMA["NEW_PRIVACY_SWITCH"]
    MUST_BE_ON_SAVED = globals()["MUST_BE_ON"]
    globals()["MUST_BE_ON"] = MUST_BE_ON_SAVED + ("TELEMETRY",)
    try:
        expect_error("switch in two groups", GOOD, "in 2 groups")
    finally:
        globals()["MUST_BE_ON"] = MUST_BE_ON_SAVED
    expect_ok("comments and blank lines", "# note\n\n" + GOOD)
    for key in MUST_BE_OFF:
        expect_error(f"{key} on", with_line(key, "1"), "must default to 0")
    for key in MUST_BE_ON:
        expect_error(f"{key} off", with_line(key, "0"), "must default to 1")
    expect_error("missing key", with_line("UPDATE_CHECK", None), "missing keys: UPDATE_CHECK")
    expect_error("unknown key", GOOD + "SEND_EVERYTHING=1\n", "unknown keys")
    expect_error("duplicate key", GOOD + "UPDATE_CHECK=0\n", "set twice")
    expect_error("no equals", GOOD + "UPDATE_CHECK\n", "expected KEY=VALUE")
    expect_error("lowercase key", GOOD + "update_check=0\n", "bad key")
    expect_error("space around value", with_line("TELEMETRY", " 0"), "extra spaces")
    expect_error("empty value", with_line("TELEMETRY", ""), "empty value")
    expect_error("bool not 0/1", with_line("TELEMETRY", "no"), "must be 0 or 1")
    expect_error("days too big", with_line("DIAGNOSTIC_HISTORY_DAYS", "365"), "between 1 and 90")
    expect_error("days negative", with_line("UPDATE_REMINDER_DAYS", "-1"), "whole number")
    expect_error("days zero", with_line("FYXA_IDLE_UNLOAD_MINUTES", "0"), "between 1 and 60")
    expect_error("recovery help on", with_line("FYXA_RECOVERY_HELP", "1"), "one of")
    expect_error("name with owner", with_line("COMPUTER_NAME", "Script's PC"), "lowercase name")
    expect_error("url in value", with_line("LANGUAGE", "https://example.invalid"), "one of")
    expect_error("long line", GOOD + "# " + "x" * 300 + "\n", "longer than")
    expect_error("control char", GOOD + "# \x1b[2J\n", "printable ASCII")
    expect_error("non-ascii", GOOD + "# café\n", "printable ASCII")
    expect_error("too many lines", GOOD + "#\n" * 600, "more than")

    if failures:
        print(f"setup defaults self-test: {failures} failure(s)")
        return 1
    print("setup defaults self-test passed.")
    return 0


def main(argv):
    if argv[1:] == ["--self-test"]:
        return self_test()
    if len(argv) != 2:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    try:
        with open(argv[1], "rb") as handle:
            data = handle.read(MAX_LINE * MAX_LINES + 1)
        if len(data) > MAX_LINE * MAX_LINES:
            raise DefaultsError("file too large")
        try:
            text = data.decode("ascii")
        except UnicodeDecodeError:
            raise DefaultsError("only printable ASCII is allowed") from None
        values = check(text)
    except (OSError, DefaultsError) as error:
        print(f"{argv[1]}: {error}", file=sys.stderr)
        return 1
    print(f"{argv[1]}: {len(values)} settings checked, privacy defaults are off.")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
