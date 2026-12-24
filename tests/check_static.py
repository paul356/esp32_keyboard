#!/usr/bin/env python3
"""Static invariants for BLE recovery, power management, and USB boot gating.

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

_IDENT = r"[A-Za-z_][A-Za-z0-9_]*"

_TOKEN_RE = re.compile(
    r"[A-Za-z_][A-Za-z0-9_]*|\d+(?:\.\d+)?|==|!=|<=|>=|&&|\|\||\+\+|--|->|[^\s]"
)


def strip_c(text):
    def replace(match):
        return "\n" * match.group(0).count("\n")

    return _COMMENT_OR_LITERAL.sub(replace, text)


def _match_delimiter(text, start, opening, closing):
    depth = 0
    for index in range(start, len(text)):
        char = text[index]
        if char == opening:
            depth += 1
        elif char == closing:
            depth -= 1
            if depth == 0:
                return index
    return -1


def _extract_functions(code):
    """Map top-level C function names to their brace-delimited bodies."""
    functions = {}
    pattern = re.compile(
        r"(?m)^[ \t]*(?:[A-Za-z_][A-Za-z0-9_ \t\*]*?)[ \t\*]+("
        + _IDENT
        + r")\s*\([^;{}]*\)\s*\{"
    )
    for match in pattern.finditer(code):
        open_brace = match.end() - 1
        close_brace = _match_delimiter(code, open_brace, "{", "}")
        if close_brace < 0:
            continue
        functions[match.group(1)] = code[open_brace + 1 : close_brace]
    return functions


def _call_matches(text, name):
    return list(re.finditer(r"\b" + re.escape(name) + r"\s*\(", text))


def _find_if_blocks(text):
    """Return brace-delimited if/else blocks with positions relative to text."""
    blocks = []
    for match in re.finditer(r"\bif\s*\(", text):
        open_paren = match.end() - 1
        close_paren = _match_delimiter(text, open_paren, "(", ")")
        if close_paren < 0:
            continue
        condition = text[open_paren + 1 : close_paren].strip()
        cursor = close_paren + 1
        while cursor < len(text) and text[cursor].isspace():
            cursor += 1
        if cursor >= len(text) or text[cursor] != "{":
            continue
        close_brace = _match_delimiter(text, cursor, "{", "}")
        if close_brace < 0:
            continue
        block = {
            "cond": condition,
            "then_start": cursor + 1,
            "then_end": close_brace,
            "then_body": text[cursor + 1 : close_brace],
            "else_body": None,
        }
        after = close_brace + 1
        while after < len(text) and text[after].isspace():
            after += 1
        if (
            text.startswith("else", after)
            and (after + 4 == len(text) or not re.match(r"\w", text[after + 4]))
        ):
            after += 4
            while after < len(text) and text[after].isspace():
                after += 1
            if after < len(text) and text[after] == "{":
                else_close = _match_delimiter(text, after, "{", "}")
                if else_close >= 0:
                    block["else_body"] = text[after + 1 : else_close]
        blocks.append(block)
    return blocks


def _is_initialized_guard(condition):
    return (
        re.search(r"\bs_boot_initialized\b", condition) is not None
        and re.search(r"!\s*s_boot_initialized\b", condition) is None
    )


def _initialized_guard_regions(text):
    regions = []
    for block in _find_if_blocks(text):
        if _is_initialized_guard(block["cond"]):
            regions.append((block["then_start"], block["then_end"]))
    return regions


def _all_calls_guarded(text, name):
    calls = _call_matches(text, name)
    if not calls:
        return False, "expected at least one call"
    regions = _initialized_guard_regions(text)
    for call in calls:
        if not any(start <= call.start() < end for start, end in regions):
            return False, "call is not guarded by s_boot_initialized"
    return True, ""


def _tokenize(text):
    return [
        (match.group(0), match.start(), match.end())
        for match in _TOKEN_RE.finditer(text)
    ]


def _skip_balanced(tokens, index, opening, closing):
    depth = 0
    while index < len(tokens):
        token = tokens[index][0]
        if token == opening:
            depth += 1
        elif token == closing:
            depth -= 1
            if depth == 0:
                return index + 1
        index += 1
    return len(tokens)


def _after_paren_header(tokens, index):
    if index + 1 >= len(tokens) or tokens[index + 1][0] != "(":
        return index + 1
    return _skip_balanced(tokens, index + 1, "(", ")")


def _statement_end(tokens, index):
    if index >= len(tokens):
        return len(tokens)
    token = tokens[index][0]
    if token == "{":
        return _skip_balanced(tokens, index, "{", "}")
    if token == "if":
        end = _statement_end(tokens, _after_paren_header(tokens, index))
        if end < len(tokens) and tokens[end][0] == "else":
            end = _statement_end(tokens, end + 1)
        return end
    if token in ("for", "while", "switch"):
        return _statement_end(tokens, _after_paren_header(tokens, index))
    if token == "do":
        body_end = _statement_end(tokens, index + 1)
        if body_end < len(tokens) and tokens[body_end][0] == "while":
            after_while = _after_paren_header(tokens, body_end)
            if after_while < len(tokens) and tokens[after_while][0] == ";":
                return after_while + 1
            return after_while
        return body_end
    if token == "else":
        return _statement_end(tokens, index + 1)

    depth_paren = 0
    depth_bracket = 0
    depth_brace = 0
    while index < len(tokens):
        token = tokens[index][0]
        if token == "(":
            depth_paren += 1
        elif token == ")":
            depth_paren = max(0, depth_paren - 1)
        elif token == "[":
            depth_bracket += 1
        elif token == "]":
            depth_bracket = max(0, depth_bracket - 1)
        elif token == "{":
            depth_brace += 1
        elif token == "}":
            depth_brace = max(0, depth_brace - 1)
        elif token == ";" and depth_paren == 0 and depth_bracket == 0 and depth_brace == 0:
            return index + 1
        index += 1
    return index


def _top_level_statements(tokens):
    statements = []
    index = 0
    while index < len(tokens):
        end = _statement_end(tokens, index)
        if end <= index:
            end = index + 1
        statements.append((index, end))
        index = end
    return statements


def _is_direct_idle_init_statement(tokens, call_start):
    for start, end in _top_level_statements(tokens):
        if tokens[start][1] != call_start:
            continue
        return [token[0] for token in tokens[start:end]] == [
            "idle_detection_init",
            "(",
            ")",
            ";",
        ]
    return False


def check_boot_gate_wiring(root, errors):
    main_path = root / "main" / "mk32_main.c"
    if not main_path.is_file():
        errors.append(f"missing {main_path}")
        return
    code = strip_c(main_path.read_text(encoding="utf-8"))
    functions = _extract_functions(code)

    required_functions = [
        "app_main",
        "detect_user_actions",
        "init_led_and_gui",
        "init_saved_state_and_services",
        "try_complete_usb_boot",
    ]
    for name in required_functions:
        if name not in functions:
            errors.append(f"mk32_main.c: missing function definition {name}")
    if any(name not in functions for name in required_functions):
        return

    # High-current/deferred initializers may only be called from their helpers.
    exclusive_calls = {
        "led_ctrl_init": "init_led_and_gui",
        "keyboard_gui_init": "init_led_and_gui",
        "restore_saved_state": "init_saved_state_and_services",
        "start_file_server": "init_saved_state_and_services",
        "idle_detection_init": "init_saved_state_and_services",
    }
    for symbol, allowed in exclusive_calls.items():
        callers = {
            fname: len(_call_matches(body, symbol))
            for fname, body in functions.items()
            if _call_matches(body, symbol)
        }
        if set(callers) != {allowed}:
            errors.append(
                f"mk32_main.c: {symbol} must be called only from {allowed} "
                f"(found callers {callers or 'none'})"
            )
        elif callers[allowed] != 1:
            errors.append(
                f"mk32_main.c: {symbol} must have exactly one call in {allowed} "
                f"(found {callers[allowed]})"
            )

    # The two deferred-init helpers are called once from each boot path.
    for helper in ("init_led_and_gui", "init_saved_state_and_services"):
        callers = {
            fname: len(_call_matches(body, helper))
            for fname, body in functions.items()
            if _call_matches(body, helper)
        }
        if callers != {"app_main": 1, "try_complete_usb_boot": 1}:
            errors.append(
                f"mk32_main.c: {helper} must be called once from app_main and once "
                f"from try_complete_usb_boot (found {callers or 'none'})"
            )

    saved_body = functions["init_saved_state_and_services"]
    restore_calls = _call_matches(saved_body, "restore_saved_state")
    server_calls = _call_matches(saved_body, "start_file_server")
    idle_calls = _call_matches(saved_body, "idle_detection_init")
    if restore_calls and idle_calls and idle_calls[0].start() <= restore_calls[0].start():
        errors.append(
            "mk32_main.c: idle_detection_init must run after restore_saved_state"
        )
    if server_calls and idle_calls and idle_calls[0].start() <= server_calls[0].start():
        errors.append(
            "mk32_main.c: idle_detection_init must run after start_file_server"
        )
    saved_tokens = _tokenize(saved_body)
    for idle_call in idle_calls:
        if not _is_direct_idle_init_statement(saved_tokens, idle_call.start()):
            errors.append(
                "mk32_main.c: idle_detection_init must be a direct function-scope "
                "statement, not nested in a conditional/loop block"
            )
            break

    app_body = functions["app_main"]
    if not re.search(
        r"\bbool\s+usb_powered\s*=\s*miscs_is_usb_powered\s*\(\s*\)", app_body
    ):
        errors.append(
            "mk32_main.c: app_main must choose the boot path from miscs_is_usb_powered()"
        )

    app_if_blocks = _find_if_blocks(app_body)
    battery_blocks = [
        block
        for block in app_if_blocks
        if re.fullmatch(r"!\s*usb_powered", block["cond"])
    ]
    if not battery_blocks:
        errors.append("mk32_main.c: app_main missing if (!usb_powered) boot branch")

    battery_has_led_gui = any(
        _call_matches(block["then_body"], "init_led_and_gui")
        for block in battery_blocks
    )
    battery_has_saved = any(
        _call_matches(block["then_body"], "init_saved_state_and_services")
        for block in battery_blocks
    )
    if not battery_has_led_gui or not battery_has_saved:
        errors.append(
            "mk32_main.c: battery path must call init_led_and_gui and "
            "init_saved_state_and_services immediately"
        )
    for block in battery_blocks:
        then_body = block["then_body"]
        if re.search(r"\bs_usb_boot_waiting\s*=\s*true\b", then_body) or any(
            _call_matches(then_body, symbol)
            for symbol in ("boot_gate_evaluate", "tud_ready", "tud_mounted")
        ):
            errors.append(
                "mk32_main.c: battery path must not enter the USB wait/gate"
            )

    usb_else_bodies = [
        block["else_body"]
        for block in battery_blocks
        if block["else_body"] is not None
    ]
    usb_wait_ok = any(
        re.search(r"\bs_usb_boot_waiting\s*=\s*true\b", else_body)
        and re.search(
            r"\bs_usb_wait_start_us\s*=\s*esp_timer_get_time\s*\(\s*\)", else_body
        )
        for else_body in usb_else_bodies
    )
    if not usb_wait_ok:
        errors.append(
            "mk32_main.c: USB branch must set s_usb_boot_waiting and start the "
            "monotonic wait clock"
        )
    for else_body in usb_else_bodies:
        if _call_matches(else_body, "init_led_and_gui") or _call_matches(
            else_body, "init_saved_state_and_services"
        ):
            errors.append(
                "mk32_main.c: USB wait branch must defer init instead of calling "
                "initializers directly"
            )

    try_complete_positions = _call_matches(app_body, "try_complete_usb_boot")
    wait_regions = [
        (block["then_start"], block["then_end"])
        for block in app_if_blocks
        if re.fullmatch(r"s_usb_boot_waiting", block["cond"])
    ]
    if not try_complete_positions:
        errors.append("mk32_main.c: app_main must call try_complete_usb_boot")
    for call in try_complete_positions:
        if not any(start <= call.start() < end for start, end in wait_regions):
            errors.append(
                "mk32_main.c: try_complete_usb_boot must be guarded by s_usb_boot_waiting"
            )

    # Battery startup order must match base 87f3e09: LED/GUI before matrix/layout
    # setup, then saved state/services (and idle init at the end of that helper).
    app_led_gui = _call_matches(app_body, "init_led_and_gui")
    app_layouts = _call_matches(app_body, "nvs_load_layouts")
    app_saved = _call_matches(app_body, "init_saved_state_and_services")
    if app_led_gui and app_layouts and app_saved:
        if not (
            app_led_gui[0].start()
            < app_layouts[0].start()
            < app_saved[0].start()
        ):
            errors.append(
                "mk32_main.c: battery startup order must be LED/GUI -> matrix/layouts "
                "-> restore/services"
            )

    try_body = functions["try_complete_usb_boot"]
    if not re.search(
        r"\btud_ready\s*\(\s*\)\s*&&\s*tud_mounted\s*\(\s*\)"
        r"|\btud_mounted\s*\(\s*\)\s*&&\s*tud_ready\s*\(\s*\)",
        try_body,
    ):
        errors.append(
            "mk32_main.c: try_complete_usb_boot must require both tud_ready() and tud_mounted()"
        )
    if not re.search(r"\bmiscs_is_usb_powered\s*\(\s*\)", try_body):
        errors.append(
            "mk32_main.c: try_complete_usb_boot must read miscs_is_usb_powered()"
        )
    if not re.search(r"\besp_timer_get_time\s*\(\s*\)", try_body):
        errors.append(
            "mk32_main.c: try_complete_usb_boot must measure elapsed time with "
            "esp_timer_get_time()"
        )
    if not re.search(r"\bUSB_BOOT_ENUM_TIMEOUT_MS\b", try_body):
        errors.append(
            "mk32_main.c: try_complete_usb_boot must pass the USB wait timeout"
        )
    if not _call_matches(try_body, "boot_gate_evaluate"):
        errors.append(
            "mk32_main.c: try_complete_usb_boot must evaluate boot_gate_evaluate()"
        )
    if not re.search(r"\bBOOT_GATE_INITIALIZE\b", try_body):
        errors.append(
            "mk32_main.c: try_complete_usb_boot must handle BOOT_GATE_INITIALIZE explicitly"
        )
    if not re.search(r"\bBOOT_GATE_ERROR\b", try_body):
        errors.append(
            "mk32_main.c: try_complete_usb_boot must handle BOOT_GATE_ERROR explicitly"
        )

    try_led_gui = _call_matches(try_body, "init_led_and_gui")
    try_saved = _call_matches(try_body, "init_saved_state_and_services")
    try_assignments = list(
        re.finditer(r"\bs_boot_initialized\s*=\s*true\s*;", try_body)
    )
    if try_led_gui and try_saved and try_led_gui[0].start() >= try_saved[0].start():
        errors.append(
            "mk32_main.c: try_complete_usb_boot must call init_led_and_gui before "
            "init_saved_state_and_services"
        )
    if not try_assignments:
        errors.append(
            "mk32_main.c: try_complete_usb_boot must mark s_boot_initialized after deferred init"
        )
    elif try_led_gui and try_saved:
        init_done_position = max(try_led_gui[0].start(), try_saved[0].start())
        if any(match.start() < init_done_position for match in try_assignments):
            errors.append(
                "mk32_main.c: try_complete_usb_boot must not mark s_boot_initialized "
                "before deferred init helpers run"
            )

    detect_body = functions["detect_user_actions"]
    for symbol in ("keyboard_task", "keyboard_gui_post_input_event_isr"):
        ok, reason = _all_calls_guarded(detect_body, symbol)
        if not ok:
            errors.append(f"mk32_main.c: detect_user_actions {symbol} {reason}")

    pwr_calls = 0
    for fname, body in functions.items():
        if _call_matches(body, "pwr_mgmt_process"):
            pwr_calls += len(_call_matches(body, "pwr_mgmt_process"))
            ok, reason = _all_calls_guarded(body, "pwr_mgmt_process")
            if not ok:
                errors.append(f"mk32_main.c: {fname} pwr_mgmt_process {reason}")
    if pwr_calls == 0:
        errors.append("mk32_main.c: missing guarded pwr_mgmt_process call")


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

    check_boot_gate_wiring(root, errors)

    if errors:
        for error in errors:
            print(f"Static check failed: {error}", file=sys.stderr)
        return 1

    print(
        "Static checks passed: no update_report_target references; "
        "GAP/GATTS callback registration and advertising start call sites are unique; "
        "USB boot gating and deferred-init wiring invariants hold"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
