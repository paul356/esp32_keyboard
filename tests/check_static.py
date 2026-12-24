#!/usr/bin/env python3
"""Static invariants for BLE recovery and power-management paths.

Comments, strings, and character literals are stripped before matching so
documentation or log labels cannot satisfy or violate the checks.
"""

import pathlib
import re
import sys

_COMMENT_OR_LITERAL = re.compile(
    r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
    re.DOTALL,
)

_REQUIRED_CALL_COUNTS = {
    "esp_ble_gap_register_callback": 1,
    "esp_ble_gatts_register_callback": 1,
    "esp_ble_gap_start_advertising": 1,
}


def strip_c(text):
    def replace(match):
        return "\n" * match.group(0).count("\n")

    return _COMMENT_OR_LITERAL.sub(replace, text)


def main():
    root = pathlib.Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else (
        pathlib.Path(__file__).resolve().parent.parent
    )
    directories = [
        root / "components" / "ble",
        root / "components" / "pwr_mgmt",
    ]

    files = []
    for directory in directories:
        if not directory.is_dir():
            print(f"Static check failed: missing directory {directory}", file=sys.stderr)
            return 1
        files.extend(
            sorted(path for path in directory.rglob("*") if path.suffix in (".c", ".h"))
        )

    sources = {
        path: strip_c(path.read_text(encoding="utf-8"))
        for path in files
    }
    errors = []

    for path, code in sources.items():
        if re.search(r"\bupdate_report_target\b", code):
            errors.append(f"{path}: forbidden update_report_target reference")

    for name, expected in _REQUIRED_CALL_COUNTS.items():
        pattern = re.compile(r"\b" + re.escape(name) + r"\s*\(")
        matches = []
        for path, code in sources.items():
            for _ in pattern.finditer(code):
                matches.append(path)
        if len(matches) != expected:
            locations = ", ".join(str(path) for path in matches) or "none"
            errors.append(
                f"{name}: expected {expected} call site(s), found {len(matches)} ({locations})"
            )

    if errors:
        for error in errors:
            print(f"Static check failed: {error}", file=sys.stderr)
        return 1

    print(
        "Static checks passed: no update_report_target references; "
        "GAP/GATTS callback registration and advertising start call sites are unique"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
