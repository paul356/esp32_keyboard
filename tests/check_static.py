#!/usr/bin/env python3
"""Static invariants for BLE recovery, power management, and USB boot gating.

Comments, strings, and character literals are stripped before matching so
documentation or log labels cannot satisfy or violate the checks.
"""

import importlib.util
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


def _c_function_body(code, name):
    match = re.search(r"\b" + re.escape(name) + r"\s*\([^;{]*\)\s*\{", code)
    if not match:
        return None
    open_brace = match.end() - 1
    close_brace = _match_delimiter(code, open_brace, "{", "}")
    if close_brace < 0:
        return None
    return code[open_brace + 1 : close_brace]



def _critical_regions(text):
    """Return (start, end_or_None, region_text) for each portENTER_CRITICAL.

    The scan is brace-aware: early returns/exits inside nested blocks do not
    terminate the region; only a matching portEXIT_CRITICAL at the same brace
    depth as the enter closes it. This ensures the whole runtime critical
    region (including tail code after early returns) is inspected.
    """
    regions = []
    enter_re = re.compile(r"\bportENTER_CRITICAL\s*\(")
    exit_re = re.compile(r"\bportEXIT_CRITICAL\s*\(")
    for enter in enter_re.finditer(text):
        open_paren = enter.end() - 1
        close_paren = _match_delimiter(text, open_paren, "(", ")")
        if close_paren < 0:
            continue
        semi = text.find(";", close_paren)
        if semi < 0:
            continue
        entry_depth = text[: semi + 1].count("{") - text[: semi + 1].count("}")
        end = None
        pos = semi + 1
        while True:
            exit_match = exit_re.search(text, pos)
            if exit_match is None:
                break
            exit_open = exit_match.end() - 1
            exit_close = _match_delimiter(text, exit_open, "(", ")")
            if exit_close < 0:
                break
            exit_semi = text.find(";", exit_close)
            if exit_semi < 0:
                break
            exit_depth = (
                text[: exit_match.start()].count("{")
                - text[: exit_match.start()].count("}")
            )
            if exit_depth <= entry_depth:
                end = exit_semi + 1
                break
            pos = exit_semi + 1
        if end is None:
            region = text[enter.start():]
        else:
            region = text[enter.start():end]
        regions.append((enter.start(), end, region))
    return regions

def _c_function_definition_body(code, name):
    match = re.search(
        r"(?m)^(?:static\s+)?(?:[\w\*]+\s+)+" + re.escape(name) +
        r"\s*\([^;{]*\)\s*\{",
        code,
    )
    if not match:
        return None
    open_brace = match.end() - 1
    close_brace = _match_delimiter(code, open_brace, "{", "}")
    if close_brace < 0:
        return None
    return code[open_brace + 1 : close_brace]


def _c_if_conditions(body):
    conditions = []
    pos = 0
    while True:
        match = re.search(r"\bif\s*\(", body[pos:])
        if not match:
            break
        open_paren = pos + match.end() - 1
        close_paren = _match_delimiter(body, open_paren, "(", ")")
        if close_paren < 0:
            break
        conditions.append(body[open_paren + 1:close_paren])
        pos = close_paren + 1
    return conditions


def _strip_outer_parens(expression):
    while len(expression) >= 2 and expression[0] == "(" and expression[-1] == ")":
        depth = 0
        wraps = False
        for index, char in enumerate(expression):
            if char == "(":
                depth += 1
            elif char == ")":
                depth -= 1
            if depth == 0:
                wraps = index == len(expression) - 1
                break
        if not wraps:
            break
        expression = expression[1:-1]
    return expression


def _norm_c_condition(condition):
    return _strip_outer_parens(re.sub(r"\s+", "", condition))


def _norm_c_call_guard(condition):
    """Return the normalized call/ESP_OK comparison, or None if the
    condition contains logical operators, extra operands, or another form.
    Redundant parentheses around the call or whole condition are allowed."""
    expression = _strip_outer_parens(re.sub(r"\s+", "", condition))
    depth = 0
    comparison = -1
    index = 0
    while index < len(expression):
        char = expression[index]
        if char == "(":
            depth += 1
        elif char == ")":
            depth -= 1
        elif depth == 0:
            if expression.startswith("!=", index):
                if comparison >= 0:
                    return None
                comparison = index
                index += 1
            elif expression.startswith("==", index) or \
                    char in "&|!?:,+-*/%<>=":
                return None
        index += 1
    if depth != 0 or comparison < 0:
        return None

    def _is_call(operand):
        if any(char in operand for char in "&|!?:,+-*/%<>="):
            return False
        return _strip_outer_parens(operand) == "keyboard_gui_begin_transient_refresh()"

    def _is_esp_ok(operand):
        return _strip_outer_parens(operand) == "ESP_OK"

    left = expression[:comparison]
    right = expression[comparison + 2:]
    if _is_call(left) and _is_esp_ok(right):
        return "keyboard_gui_begin_transient_refresh()!=ESP_OK"
    if _is_esp_ok(left) and _is_call(right):
        return "ESP_OK!=keyboard_gui_begin_transient_refresh()"
    return None


def _require_call_order(label, code, func_name, markers, errors):
    body = _c_function_body(code, func_name)
    if body is None:
        errors.append(f"{label}: missing function {func_name}")
        return
    positions = []
    for marker in markers:
        pos = body.find(marker)
        if pos < 0:
            errors.append(f"{label}: {func_name} missing {marker}")
            return
        positions.append(pos)
    if positions != sorted(positions) or len(set(positions)) != len(positions):
        errors.append(f"{label}: {func_name} must call {markers} in that order")


def check_mouse_invariants(root, errors):
    hid_desc_path = root / "components" / "hid_desc" / "hid_desc.c"
    if not hid_desc_path.is_file():
        errors.append(f"missing {hid_desc_path}")
        return
    hid_code = strip_c(hid_desc_path.read_text(encoding="utf-8"))
    match = re.search(r"\bdesc_hid_report\s*\[\s*\]\s*=\s*\{", hid_code)
    if not match:
        errors.append("hid_desc.c: missing desc_hid_report initializer")
    else:
        open_brace = match.end() - 1
        close_brace = _match_delimiter(hid_code, open_brace, "{", "}")
        if close_brace < 0:
            errors.append("hid_desc.c: unterminated desc_hid_report initializer")
        else:
            body = hid_code[open_brace + 1 : close_brace]
            ids = re.findall(r"\bREPORT_ID_[A-Z0-9_]+\b", body)
            expected = {"REPORT_ID_KEYBOARD", "REPORT_ID_NKRO", "REPORT_ID_MOUSE"}
            if sorted(ids) != sorted(expected):
                errors.append(
                    "hid_desc.c: desc_hid_report must contain each report ID once "
                    f"(expected {sorted(expected)}, found {sorted(ids)})"
                )
            if ids.count("REPORT_ID_MOUSE") != 1:
                errors.append("hid_desc.c: REPORT_ID_MOUSE must appear exactly once")
            if len(ids) != len(set(ids)):
                errors.append("hid_desc.c: duplicate report IDs in desc_hid_report")
            if len(re.findall(r"\bHID_REPORT_DESC_MOUSE_5BTN\b", body)) != 1:
                errors.append("hid_desc.c: mouse report descriptor must appear exactly once")
        get_desc_body = _c_function_body(hid_code, "get_hid_report_desc")
        if get_desc_body is None:
            errors.append("hid_desc.c: missing get_hid_report_desc")
        else:
            for needed in (
                "report_start[0] = desc_hid_report;",
                "report_len[0] = sizeof(desc_hid_report);",
                "return 1;",
            ):
                if needed not in get_desc_body:
                    errors.append(
                        "hid_desc.c: get_hid_report_desc must return the single composite "
                        f"BLE report map (missing {needed})"
                    )
            if "&desc_hid_report[" in get_desc_body:
                errors.append("hid_desc.c: BLE must not slice desc_hid_report into multiple report maps")

    hid_hdr_path = root / "components" / "hid_desc" / "include" / "hid_desc.h"
    if not hid_hdr_path.is_file():
        errors.append(f"missing {hid_hdr_path}")
    else:
        hid_hdr = strip_c(hid_hdr_path.read_text(encoding="utf-8"))
        if not re.search(r"#\s*define\s+HID_REPORT_DESC_MAX_NUM\s+1\b", hid_hdr):
            errors.append("hid_desc.h: HID_REPORT_DESC_MAX_NUM must be 1 for the composite BLE map")
        if not re.search(r"#\s*define\s+BLE_HID_REPORT_MAP_INDEX\s+0\b", hid_hdr):
            errors.append("hid_desc.h: BLE_HID_REPORT_MAP_INDEX must be 0 (single composite map)")

    mouse_paths = [
        root / "components" / "tmk_core" / "common" / "mousekey.c",
        root / "components" / "tmk_core" / "common" / "mouse_report.c",
        root / "components" / "tmk_core" / "common" / "esp32s3" / "keyboard_report.c",
        root / "components" / "ble" / "ble_events.c",
        root / "components" / "ble" / "ble_device.c",
    ]
    for path in mouse_paths:
        if not path.is_file():
            errors.append(f"missing mouse path file {path}")
            continue
        code = strip_c(path.read_text(encoding="utf-8"))
        if re.search(r"\bupdate_report_target\b", code):
            errors.append(f"{path}: mouse path must not call update_report_target")
        if re.search(r"\b(?:report_target(?:\.target)?|target)\s*=\s*TARGET_[A-Z0-9_]+", code):
            errors.append(f"{path}: mouse path must not mutate report target directly")

    for path in (root / "components").rglob("*"):
        if not path.is_file():
            continue
        if path.suffix in (".c", ".h"):
            code = strip_c(path.read_text(encoding="utf-8"))
        elif path.name == "CMakeLists.txt":
            code = path.read_text(encoding="utf-8")
        else:
            continue
        if re.search(r"\bmouse_" r"mode\w*\b", code):
            errors.append(f"{path}: dedicated mouse mode must not exist")
        if re.search(r"\bMOUSE_" r"LAYER\b", code):
            errors.append(f"{path}: dedicated mouse layer must not exist")

    keymap_const_path = root / "components" / "keymap" / "include" / "keymap_const.h"
    if not keymap_const_path.is_file():
        errors.append(f"missing {keymap_const_path}")
    else:
        keymap_const = strip_c(keymap_const_path.read_text(encoding="utf-8"))
        if not re.search(r"#\s*define\s+LAYERS\s+3\b", keymap_const):
            errors.append("keymap_const.h: LAYERS must be 3")
        if re.search(r"#\s*define\s+MOUSE_\w+", keymap_const):
            errors.append("keymap_const.h: no dedicated mouse layer constant allowed")

    keymap_path = root / "components" / "keymap" / "keymap.c"
    if not keymap_path.is_file():
        errors.append(f"missing {keymap_path}")
    else:
        keymap_raw = keymap_path.read_text(encoding="utf-8")
        keymap_code = strip_c(keymap_raw)
        names_match = re.search(
            r"\bdefault_layout_names\s*(?:\[[^\]]*\])+\s*=\s*\{([^}]*)\}", keymap_raw
        )
        if not names_match:
            errors.append("keymap.c: missing default_layout_names initializer")
        else:
            names = re.findall(r'"([^"]*)"', names_match.group(1))
            if names != ["Layer 0", "Layer 1", "Layer 2"]:
                errors.append(
                    f"keymap.c: default layout names must be exactly Layer 0/1/2 (found {names})"
                )
        if re.search(r"\bTG\s*\(", keymap_code):
            errors.append("keymap.c: default keymap must not toggle a dedicated mouse layer")

    layout_store_path = root / "components" / "keymap" / "layout_store.c"
    if not layout_store_path.is_file():
        errors.append(f"missing {layout_store_path}")
    else:
        layout_store = strip_c(layout_store_path.read_text(encoding="utf-8"))
        if re.search(r"\bnvs_append_\w+\b", layout_store) or re.search(
            r"\bdup_layer_name\b", layout_store
        ):
            errors.append("layout_store.c: append-layer migration must be removed")
        read_cfg_body = _c_function_body(layout_store, "nvs_read_keymap_cfg")
        if read_cfg_body is None or not re.search(r"\blayers\s*>\s*LAYERS\b", read_cfg_body):
            errors.append("layout_store.c: stored layouts above LAYERS must fall back to defaults")

    action_path = root / "components" / "tmk_core" / "common" / "action.c"
    if not action_path.is_file():
        errors.append(f"missing {action_path}")
    else:
        action_code = strip_c(action_path.read_text(encoding="utf-8"))
        if re.search(r"\bmouse_" r"mode\w*\b", action_code):
            errors.append("action.c: mouse keys must not be gated by a mouse mode")
        if not re.search(
            r"\bcase\s+ACT_MOUSEKEY\s*:\s*if\s*\(\s*event\.pressed\s*\)", action_code
        ):
            errors.append("action.c: ACT_MOUSEKEY must execute without a mode guard")
        register_body = _c_function_body(action_code, "register_code")
        if register_body is None or not re.search(
            r"\bIS_MOUSEKEY\s*\(\s*code\s*\)\s*\{\s*mousekey_on\s*\(\s*code\s*\)", register_body
        ):
            errors.append("action.c: register_code mouse path must execute without a mode guard")
        unregister_body = _c_function_body(action_code, "unregister_code")
        if unregister_body is None or not re.search(
            r"\bIS_MOUSEKEY\s*\(\s*code\s*\)\s*\{\s*mousekey_off\s*\(\s*code\s*\)", unregister_body
        ):
            errors.append("action.c: unregister_code mouse path must execute without a mode guard")
        clear_body = _c_function_body(action_code, "clear_keyboard_but_mods_and_keys")
        if clear_body is None or "mousekey_reset();" not in clear_body:
            errors.append("action.c: layer clear must call atomic mousekey_reset()")
        if clear_body is not None and (
            "mousekey_clear" in clear_body or "mousekey_send" in clear_body
        ):
            errors.append("action.c: layer clear must not split mousekey_clear()/mousekey_send()")

    ble_events_path = root / "components" / "ble" / "ble_events.c"
    if not ble_events_path.is_file():
        errors.append(f"missing {ble_events_path}")
    else:
        ble_events_code = strip_c(ble_events_path.read_text(encoding="utf-8"))
        for handler in ("battery_event_handler", "keyboard_event_handler", "clear_bonds_event_handler"):
            body = _c_function_body(ble_events_code, handler)
            if body is None or "ble_hid_lock(" not in body or "ble_hid_unlock(" not in body:
                errors.append(f"ble_events.c: {handler} must hold the BLE HID lifecycle lock")
        post_body = _c_function_body(ble_events_code, "ble_post_mouse_event")
        if post_body is None:
            errors.append("ble_events.c: missing guarded ble_post_mouse_event")
        else:
            if "is_ble_ready()" not in post_body:
                errors.append("ble_events.c: ble_post_mouse_event must check is_ble_ready()")
            if "drv_loop_post_event" not in post_body:
                errors.append("ble_events.c: ble_post_mouse_event must post the event")
        keyboard_handler_body = _c_function_body(ble_events_code, "keyboard_event_handler")
        if keyboard_handler_body is None:
            errors.append("ble_events.c: missing keyboard_event_handler")
        else:
            for needed in (
                "BLE_HID_REPORT_MAP_INDEX",
                "REPORT_ID_KEYBOARD",
                "REPORT_ID_NKRO",
                "esp_hidd_dev_input_set",
            ):
                if needed not in keyboard_handler_body:
                    errors.append(f"ble_events.c: keyboard_event_handler must use {needed}")
        mouse_handler_body = _c_function_body(ble_events_code, "mouse_event_handler")
        if mouse_handler_body is None:
            errors.append("ble_events.c: missing mouse_event_handler")
        else:
            for needed in (
                "keyboard_mouse_generation_is_current(",
                "ble_hid_lock()",
                "is_ble_ready()",
                "ble_hid_unlock()",
                "BLE_HID_REPORT_MAP_INDEX",
                "REPORT_ID_MOUSE",
                "esp_hidd_dev_input_set",
            ):
                if needed not in mouse_handler_body:
                    errors.append(f"ble_events.c: mouse_event_handler must check {needed}")

    keyboard_report_path = root / "components" / "tmk_core" / "common" / "esp32s3" / "keyboard_report.c"
    if not keyboard_report_path.is_file():
        errors.append(f"missing {keyboard_report_path}")
    else:
        keyboard_report_code = strip_c(keyboard_report_path.read_text(encoding="utf-8"))
        for needed in ("ble_hid_send_mouse_report", "ble_post_mouse_event",
                       "s_mouse_force_direct_send", "s_mouse_route_generation"):
            if needed not in keyboard_report_code:
                errors.append(f"keyboard_report.c: missing mouse routing element {needed}")
        release_body = _c_function_body(keyboard_report_code, "keyboard_mouse_release_locked")
        if release_body is None or "__atomic_add_fetch(&s_mouse_route_generation" not in release_body:
            errors.append("keyboard_report.c: release must invalidate queued mouse reports")
        else:
            _require_call_order(
                "keyboard_report.c", keyboard_report_code, "keyboard_mouse_release_locked",
                ["__atomic_add_fetch(&s_mouse_route_generation", "s_mouse_force_direct_send = true", "mousekey_reset()"],
                errors,
            )
        send_body = _c_function_body(keyboard_report_code, "send_mouse_to_queue")
        if send_body is None or "s_mouse_force_direct_send" not in send_body:
            errors.append("keyboard_report.c: send_mouse_to_queue must force direct send for releases")

    control_path = root / "components" / "control" / "function_control.c"
    if not control_path.is_file():
        errors.append(f"missing {control_path}")
    else:
        control_code = strip_c(control_path.read_text(encoding="utf-8"))
        _require_call_order(
            "function_control.c", control_code, "update_report_target",
            ["keyboard_mouse_release_locked", "function_state.report_target.target = target"],
            errors,
        )
        _require_call_order(
            "function_control.c", control_code, "update_ble_report_target_conn",
            ["keyboard_mouse_release_locked", "ble_hid_set_active_connection",
             "function_state.report_target.target = TARGET_BLE"],
            errors,
        )
        _require_call_order(
            "function_control.c", control_code, "toggle_ble_broadcast_mode",
            ["keyboard_mouse_release_locked", "ble_hid_set_broadcast_mode"],
            errors,
        )

    ble_device_path = root / "components" / "ble" / "ble_device.c"
    if not ble_device_path.is_file():
        errors.append(f"missing {ble_device_path}")
    else:
        ble_device_code = strip_c(ble_device_path.read_text(encoding="utf-8"))
        if re.search(r"#\s*define\s+REPORT_ID_MOUSE\b", ble_device_code):
            errors.append("ble_device.c: must use report.h REPORT_ID_MOUSE, not a private define")
        if re.search(r"\bBLE_MOUSE_MAP_INDEX\b", ble_device_code):
            errors.append("ble_device.c: stale BLE_MOUSE_MAP_INDEX; use BLE_HID_REPORT_MAP_INDEX")
        init_ble_body = _c_function_body(ble_device_code, "init_ble_device")
        if init_ble_body is None:
            errors.append("ble_device.c: missing init_ble_device")
        else:
            for needed in (
                "get_hid_report_desc(starts, len, HID_REPORT_DESC_MAX_NUM)",
                "report_num != 1",
                "ble_hid_config.report_maps = &report_maps[0]",
                "ble_hid_config.report_maps_len = report_num",
            ):
                if needed not in init_ble_body:
                    errors.append(f"ble_device.c: BLE report map setup missing {needed}")
        send_mouse_body = _c_function_body(ble_device_code, "ble_hid_send_mouse_report")
        if send_mouse_body is None:
            errors.append("ble_device.c: missing ble_hid_send_mouse_report")
        else:
            for needed in ("BLE_HID_REPORT_MAP_INDEX", "REPORT_ID_MOUSE", "esp_hidd_dev_input_set"):
                if needed not in send_mouse_body:
                    errors.append(f"ble_device.c: mouse send missing {needed}")
        _require_call_order(
            "ble_device.c", ble_device_code, "deinit_ble_device",
            ["ble_hid_begin_deinit", "keyboard_mouse_release_locked", "ble_teardown_stack_locked"],
            errors,
        )
        if "keyboard_mouse_reset();" in ble_device_code:
            errors.append("ble_device.c: deinit must not use unsuppressed keyboard_mouse_reset()")

    ble_events_path = root / "components" / "ble" / "ble_events.c"
    if ble_events_path.is_file():
        ble_events_code = strip_c(ble_events_path.read_text(encoding="utf-8"))
        if re.search(r"\bBLE_MOUSE_MAP_INDEX\b", ble_events_code):
            errors.append("ble_events.c: stale BLE_MOUSE_MAP_INDEX; use BLE_HID_REPORT_MAP_INDEX")

    ble_security_path = root / "components" / "ble" / "ble_hid_security.c"
    if not ble_security_path.is_file():
        errors.append(f"missing {ble_security_path}")
    else:
        security_code = strip_c(ble_security_path.read_text(encoding="utf-8"))
        for needed in (
            "__wrap_esp_ble_gatts_create_attr_tab",
            "ESP_GATT_PERM_READ_ENCRYPTED",
            "ESP_GATT_PERM_WRITE_ENCRYPTED",
            "ESP_GATT_UUID_HID_REPORT_MAP",
            "ESP_GATT_UUID_HID_REPORT",
        ):
            if needed not in security_code:
                errors.append(f"ble_hid_security.c: missing {needed}")
    ble_cmake_path = root / "components" / "ble" / "CMakeLists.txt"
    if not ble_cmake_path.is_file():
        errors.append(f"missing {ble_cmake_path}")
    else:
        ble_cmake = ble_cmake_path.read_text(encoding="utf-8")
        if "ble_hid_security.c" not in ble_cmake:
            errors.append("ble/CMakeLists.txt: missing ble_hid_security.c")
        if "--wrap=esp_ble_gatts_create_attr_tab" not in ble_cmake:
            errors.append("ble/CMakeLists.txt: missing esp_ble_gatts_create_attr_tab link wrap")
        if "-u,__wrap_esp_ble_gatts_create_attr_tab" not in ble_cmake:
            errors.append("ble/CMakeLists.txt: missing -u pull of __wrap_esp_ble_gatts_create_attr_tab")

    display_bt_path = root / "components" / "display" / "keyboard_gui_bluetooth.c"
    if display_bt_path.is_file():
        display_bt_code = strip_c(display_bt_path.read_text(encoding="utf-8"))
        for forbidden in ("esp_hidd_dev_set_active_conn", "esp_hidd_dev_set_broadcast_mode",
                          "esp_hidd_dev_input_set"):
            if forbidden in display_bt_code:
                errors.append(f"keyboard_gui_bluetooth.c: must use synchronized BLE helpers, not {forbidden}")
    function_key_path = root / "components" / "keymap" / "function_key.c"
    if function_key_path.is_file():
        function_key_code = strip_c(function_key_path.read_text(encoding="utf-8"))
        for forbidden in ("esp_hidd_dev_set_active_conn", "esp_hidd_dev_set_broadcast_mode"):
            if forbidden in function_key_code:
                errors.append(f"function_key.c: must use synchronized BLE helpers, not {forbidden}")

    for path in (root / "components").rglob("*"):
        if path.suffix in (".c", ".h") and path.is_file():
            code = strip_c(path.read_text(encoding="utf-8"))
            if "ble_post_mouse_event" in code and path.name not in (
                "ble_events.c", "ble_events.h", "keyboard_report.c",
            ):
                errors.append(f"{path}: ble_post_mouse_event must only be used by the guarded BLE mouse path")


def _char_registration_ok(code, uuid_name, perm, prop):
    for match in re.finditer(re.escape(uuid_name), code):
        window = code[match.end():match.end() + 600]
        if "esp_ble_gatts_add_char(" in window and perm in window and prop in window:
            return True
    return False


def check_password_lockout_policy_invariants(root, errors):
    policy_hdr_path = root / "components" / "password_manager" / "include" / "password_policy.h"
    policy_src_path = root / "components" / "password_manager" / "password_policy.c"
    admin_src_path = root / "components" / "password_manager" / "password_admin.c"
    gui_path = root / "components" / "display" / "keyboard_gui_passwords.c"

    if not policy_hdr_path.is_file() or not policy_src_path.is_file():
        errors.append("missing password_policy.c/.h for lockout policy")
        return

    policy_hdr_raw = policy_hdr_path.read_text(encoding="utf-8")
    policy_hdr = strip_c(policy_hdr_raw)
    policy_src = strip_c(policy_src_path.read_text(encoding="utf-8"))
    for name, value in (
        ("PM_LOCKOUT_THRESHOLD", "5u"),
        ("PM_LOCKOUT_BASE_S", "60u"),
        ("PM_LOCKOUT_MAX_S", "60u"),
    ):
        if not re.search(
            r"#\s*define\s+" + name + r"\s+" + re.escape(value) + r"\b",
            policy_hdr,
        ):
            errors.append(f"password_policy.h: {name} must be {value}")

    duration_body = _c_function_body(policy_src, "pm_lockout_duration_s")
    if not duration_body:
        errors.append("password_policy.c: missing pm_lockout_duration_s")
    else:
        for needed in ("PM_LOCKOUT_THRESHOLD", "PM_LOCKOUT_BASE_S", "PM_LOCKOUT_MAX_S"):
            if needed not in duration_body:
                errors.append(
                    f"password_policy.c: pm_lockout_duration_s must use {needed}"
                )
        for pattern, label in (
            (r"\bexponent\b", "exponent"),
            (r"\bwhile\b", "looping escalation"),
            (r"\*\s*2", "doubling escalation"),
            (r"<<\s*", "shift escalation"),
            (r"\bdoubl", "doubling escalation"),
            (r"3600", "3600 s escalation"),
        ):
            if re.search(pattern, duration_body):
                errors.append(
                    f"password_policy.c: pm_lockout_duration_s must not contain {label}"
                )
    if "3600" in policy_src:
        errors.append("password_policy.c: lockout policy must not reference 3600 s")
    if re.search(r"exponential|doubling", policy_hdr_raw, re.I):
        errors.append(
            "password_policy.h: lockout comments must describe the fixed 60 s cap"
        )

    if admin_src_path.is_file():
        admin_src = strip_c(admin_src_path.read_text(encoding="utf-8"))
        if "PM_LOCKOUT_MAX_S" not in admin_src:
            errors.append(
                "password_admin.c: result remaining seconds must clamp via PM_LOCKOUT_MAX_S"
            )
    if gui_path.is_file():
        gui_raw = gui_path.read_text(encoding="utf-8")
        if "3600" in gui_raw:
            errors.append(
                "keyboard_gui_passwords.c: lockout status/comment must not assume 3600 s"
            )

    doc_paths = [root / "README.md", root / "README_CN.md"]
    docs_dir = root / "docs"
    if docs_dir.is_dir():
        doc_paths.extend(sorted(docs_dir.rglob("*.md")))
    forbidden_doc = re.compile(r"3600|doubl|exponential|倍增|指数|加倍", re.I)
    for doc_path in doc_paths:
        if not doc_path.is_file():
            continue
        try:
            rel = doc_path.relative_to(root)
        except ValueError:
            rel = doc_path
        for lineno, line in enumerate(
            doc_path.read_text(encoding="utf-8").splitlines(), start=1
        ):
            if "lockout" not in line.lower() and "锁定" not in line:
                continue
            if forbidden_doc.search(line):
                errors.append(
                    f"{rel}:{lineno}: lockout docs must describe the fixed 60 s cap, "
                    "not 3600/escalation"
                )


def check_password_backup_invariants(root, errors):
    header_path = root / "components" / "ble" / "private_include" / "layout_service.h"
    service_path = root / "components" / "ble" / "layout_service.c"
    backup_path = root / "components" / "password_manager" / "password_backup.c"
    backup_hdr_path = root / "components" / "password_manager" / "include" / "password_backup.h"
    vault_path = root / "components" / "password_manager" / "password_vault.c"
    vault_hdr_path = root / "components" / "password_manager" / "include" / "password_vault.h"
    if not header_path.is_file() or not service_path.is_file():
        errors.append("missing BLE layout service files")
        return
    header = strip_c(header_path.read_text(encoding="utf-8"))
    service = strip_c(service_path.read_text(encoding="utf-8"))
    expected_uuids = {
        "PASSWORD_BACKUP_DATA_CHAR_UUID": "0xE101",
        "PASSWORD_BACKUP_SELECT_CHAR_UUID": "0xE102",
        "PASSWORD_ADMIN_COMMAND_CHAR_UUID": "0xE104",
        "PASSWORD_ADMIN_RESULT_CHAR_UUID": "0xE105",
    }
    for name, value in expected_uuids.items():
        if not re.search(r"#\s*define\s+" + name + r"\s+" + re.escape(value) + r"\b", header):
            errors.append(f"layout_service.h: missing {name} {value}")
    for name in ("PASSWORD_BACKUP_INDEX_CHAR_UUID", "0xE103"):
        if re.search(r"\b" + re.escape(name) + r"\b", header) or re.search(
            r"\b" + re.escape(name) + r"\b", service
        ):
            errors.append(f"layout_service: legacy backup index {name} must be removed")

    if not _char_registration_ok(service, "PASSWORD_BACKUP_DATA_CHAR_UUID",
                                 "ESP_GATT_PERM_READ_ENCRYPTED",
                                 "ESP_GATT_CHAR_PROP_BIT_READ"):
        errors.append("layout_service.c: backup data char must use encrypted read-only registration")
    if not _char_registration_ok(service, "PASSWORD_BACKUP_SELECT_CHAR_UUID",
                                 "ESP_GATT_PERM_WRITE_ENCRYPTED",
                                 "ESP_GATT_CHAR_PROP_BIT_WRITE"):
        errors.append("layout_service.c: backup select char must use encrypted write-only registration")
    if not _char_registration_ok(service, "PASSWORD_ADMIN_COMMAND_CHAR_UUID",
                                 "ESP_GATT_PERM_WRITE_ENCRYPTED",
                                 "ESP_GATT_CHAR_PROP_BIT_WRITE"):
        errors.append("layout_service.c: admin command char must use encrypted write-only registration")
    if not _char_registration_ok(service, "PASSWORD_ADMIN_RESULT_CHAR_UUID",
                                 "ESP_GATT_PERM_READ_ENCRYPTED",
                                 "ESP_GATT_CHAR_PROP_BIT_READ"):
        errors.append("layout_service.c: admin result char must use encrypted read-only registration")

    char_adds = len(re.findall(r"\besp_ble_gatts_add_char\s*\(", service))
    if char_adds != 13:
        errors.append(
            f"layout_service.c: expected 13 characteristic registrations, found {char_adds}"
        )

    count_match = re.search(r"#\s*define\s+LAYOUT_SERVICE_HANDLE_COUNT\s+(\d+)\b", service)
    if not count_match or int(count_match.group(1)) < 27:
        errors.append("layout_service.c: LAYOUT_SERVICE_HANDLE_COUNT must cover 13 characteristics")
    if not re.search(r"esp_ble_gatts_create_service\s*\([^;]*LAYOUT_SERVICE_HANDLE_COUNT", service):
        errors.append("layout_service.c: create_service must use LAYOUT_SERVICE_HANDLE_COUNT")

    read_pos = service.find("case ESP_GATTS_READ_EVT:")
    write_pos = service.find("case ESP_GATTS_WRITE_EVT:")
    exec_pos = service.find("case ESP_GATTS_EXEC_WRITE_EVT:")
    if read_pos < 0 or write_pos < 0 or exec_pos < 0 or not (read_pos < write_pos < exec_pos):
        errors.append("layout_service.c: could not locate GATT read/write handler sections")
    else:
        read_section = service[read_pos:write_pos]
        write_section = service[write_pos:exec_pos]
        if re.search(r"\bpassword_manager_admin_command\b", read_section):
            errors.append("layout_service.c: admin command must not execute in the READ branch")
        e104_read = re.search(
            r"param->read\.handle\s*==\s*password_admin_command_char_handle\s*\)\s*\{[^}]*ESP_GATT_READ_NOT_PERMIT",
            read_section,
        )
        if not e104_read:
            errors.append("layout_service.c: read of admin command char must return READ_NOT_PERMIT")
        e105_read = re.search(
            r"param->read\.handle\s*==\s*password_admin_result_char_handle",
            read_section,
        )
        if not e105_read or "password_manager_admin_result" not in read_section[
            e105_read.end():e105_read.end() + 900
        ]:
            errors.append("layout_service.c: E105 read must return password_manager_admin_result")
        e104_write = re.search(
            r"param->write\.handle\s*==\s*password_admin_command_char_handle",
            write_section,
        )
        if not e104_write or "password_manager_admin_command" not in write_section[
            e104_write.end():e104_write.end() + 500
        ]:
            errors.append("layout_service.c: E104 write must execute password_manager_admin_command")
        if not re.search(r"\bpassword_manager_admin_command\s*\(\s*param->write\.value\s*,\s*param->write\.len\b", write_section):
            errors.append("layout_service.c: E104 write must pass the complete write frame")
        e105_write_ok = False
        for match in re.finditer(
            r"param->write\.handle\s*==\s*password_admin_result_char_handle", write_section
        ):
            window = write_section[match.end():match.end() + 500]
            if "ESP_GATT_WRITE_NOT_PERMIT" in window:
                e105_write_ok = True
                break
        if not e105_write_ok:
            errors.append("layout_service.c: write to admin result char must return WRITE_NOT_PERMIT")
        e104_prepare_ok = False
        for match in re.finditer(
            r"param->write\.handle\s*==\s*password_admin_command_char_handle", write_section
        ):
            window = write_section[match.end():match.end() + 500]
            if "ESP_GATT_WRITE_NOT_PERMIT" in window:
                e104_prepare_ok = True
                break
        if not e104_prepare_ok:
            errors.append("layout_service.c: E104 must reject prepared writes with WRITE_NOT_PERMIT")
        # E102 select uses the structured parser and passes kind/offset/name.
        e102_write = re.search(
            r"param->write\.handle\s*==\s*password_backup_select_char_handle", write_section
        )
        if not e102_write:
            errors.append("layout_service.c: missing E102 select write branch")
        else:
            window = write_section[e102_write.end():e102_write.end() + 1800]
            for needed in ("pm_backup_parse_select", "password_manager_backup_select",
                           "pm_backup_session_clear",
                           "selection.kind", "selection.offset", "selection.name"):
                if needed not in window:
                    errors.append(f"layout_service.c: E102 write must use {needed}")
        if "PASSWORD_BACKUP_INDEX_CHAR_UUID" in read_section or "password_backup_index" in read_section:
            errors.append("layout_service.c: E103 index read must be removed")
        if "PASSWORD_BACKUP_INDEX_CHAR_UUID" in write_section or "password_backup_index" in write_section:
            errors.append("layout_service.c: E103 index write handling must be removed")

    admin_path = root / "components" / "password_manager" / "password_admin.c"
    admin_hdr_path = root / "components" / "password_manager" / "include" / "password_admin.h"
    if not admin_path.is_file() or not admin_hdr_path.is_file():
        errors.append("missing password_admin.c/.h")
    else:
        admin_code = strip_c(admin_path.read_text(encoding="utf-8"))
        admin_hdr = strip_c(admin_hdr_path.read_text(encoding="utf-8"))
        for forbidden in (
            "update_report_target",
            "password_manager_type_password",
            "pm_output_job",
            "PM_OUTPUT_TYPING",
            "pm_vault_unlock",
            "printf",
            "puts",
            "PM_ADMIN_OPCODE_INPUT",
            "OPCODE_TYPING",
        ):
            if re.search(r"\b" + re.escape(forbidden) + r"\b", admin_code) or re.search(
                r"\b" + re.escape(forbidden) + r"\b", admin_hdr
            ):
                errors.append(f"password_admin: forbidden symbol {forbidden}")
        if re.search(r"\bESP_LOG\w*\b", admin_code) or re.search(r"\bESP_LOG\w*\b", admin_hdr):
            errors.append("password_admin: must not log frames, names or secrets")
        if re.search(r"\bpm_vault_manage_(?:add|update|delete)\b", admin_code) is None:
            errors.append("password_admin.c: missing vault management execution calls")
        for name, value in (
            ("PM_ADMIN_VERSION", "1u"),
            ("PM_ADMIN_FRAME_HEADER_LEN", "10u"),
            ("PM_ADMIN_FRAME_MAX_LEN", "168u"),
            ("PM_ADMIN_RESULT_LEN", "8u"),
            ("PM_ADMIN_OPCODE_SETUP", "1u"),
            ("PM_ADMIN_OPCODE_ADD", "2u"),
            ("PM_ADMIN_OPCODE_UPDATE", "3u"),
            ("PM_ADMIN_OPCODE_DELETE", "4u"),
        ):
            if not re.search(r"#\s*define\s+" + name + r"\s+" + re.escape(value) + r"\b", admin_hdr):
                errors.append(f"password_admin.h: missing {name} {value}")
        if not re.search(r"\bpm_admin_execute\s*\(", admin_hdr):
            errors.append("password_admin.h: missing pm_admin_execute")

    policy_hdr_path = root / "components" / "password_manager" / "include" / "password_policy.h"
    policy_src_path = root / "components" / "password_manager" / "password_policy.c"
    if not policy_hdr_path.is_file() or not policy_src_path.is_file():
        errors.append("missing password_policy.c/.h")
    else:
        policy_hdr = strip_c(policy_hdr_path.read_text(encoding="utf-8"))
        policy_src = strip_c(policy_src_path.read_text(encoding="utf-8"))
        if not re.search(r"#\s*define\s+PM_NAME_MAX_LEN\s+15u\b", policy_hdr):
            errors.append("password_policy.h: PM_NAME_MAX_LEN must be 15")
        if not re.search(r"#\s*define\s+PM_RECORD_FORMAT_VERSION\s+3u\b", policy_hdr):
            errors.append("password_policy.h: PM_RECORD_FORMAT_VERSION must be 3")
        if not re.search(r"#\s*define\s+PM_RECORD_HEADER_FIXED_LEN\s+4u\b", policy_hdr):
            errors.append("password_policy.h: PM_RECORD_HEADER_FIXED_LEN must be 4 (no ID byte)")
        if not re.search(r"#\s*define\s+PM_RECORD_AAD_MAX_LEN\s+\(PM_RECORD_HEADER_FIXED_LEN \+ PM_NAME_MAX_LEN\)", policy_hdr):
            errors.append("password_policy.h: PM_RECORD_AAD_MAX_LEN must be 4+15")
        for needed in ("PM_ERR_DUPLICATE_NAME", "PM_ERR_RESERVED_NAME"):
            if needed not in policy_hdr:
                errors.append(f"password_policy.h: missing {needed}")
        for forbidden in ("PM_ID_MIN", "PM_ID_MAX", "pm_id_is_valid", "pm_find_free_id",
                          "expected_id", "out_id"):
            if forbidden in policy_hdr or forbidden in policy_src:
                errors.append(f"password_policy: legacy ID symbol {forbidden} must be removed")

    for symbol in ("password_manager_backup_select", "password_manager_backup_read_chunk",
                   "pm_backup_parse_select", "pm_vault_read_name_list"):
        if not re.search(r"\b" + symbol + r"\s*\(", service) and symbol in (
            "password_manager_backup_select", "password_manager_backup_read_chunk"
        ):
            errors.append(f"layout_service.c: missing {symbol} call")
    if re.search(r"\bpassword_manager_backup_index\b|\bpm_vault_backup_index\b|PM_BACKUP_INDEX_LEN", service):
        errors.append("layout_service.c: legacy backup index API must be removed")
    if len(re.findall(r"\bpm_backup_session_init\s*\(", service)) < 1:
        errors.append("layout_service.c: fresh connection context must initialize backup session")
    if len(re.findall(r"\bpm_backup_session_clear\s*\(", service)) < 4:
        errors.append(
            "layout_service.c: backup selection must be cleared/freed on select/cleanup/reject"
        )
    service_functions = _extract_functions(service)
    cleanup_body = service_functions.get("cleanup_connection_data")
    if cleanup_body is None or "pm_backup_session_clear" not in cleanup_body:
        errors.append("layout_service.c: cleanup_connection_data must release backup snapshot")

    if backup_hdr_path.is_file():
        backup_hdr = strip_c(backup_hdr_path.read_text(encoding="utf-8"))
        for name, value in (
            ("PM_BACKUP_SELECT_PAYLOAD_MAX", "19u"),
            ("PM_BACKUP_KIND_META", "0u"),
            ("PM_BACKUP_KIND_NAME_LIST", "1u"),
            ("PM_BACKUP_KIND_RECORD", "2u"),
        ):
            if not re.search(r"#\s*define\s+" + name + r"\s+" + re.escape(value) + r"\b", backup_hdr):
                errors.append(f"password_backup.h: missing {name} {value}")
        if "selector" in backup_hdr or "PM_BACKUP_INDEX" in backup_hdr:
            errors.append("password_backup.h: selector/index ID protocol must be removed")
        for symbol in ("pm_backup_session_init", "pm_backup_session_clear"):
            if not re.search(r"\b" + symbol + r"\s*\(", backup_hdr):
                errors.append(f"password_backup.h: missing {symbol} declaration")
    else:
        errors.append("missing password_backup.h")

    if vault_hdr_path.is_file():
        vault_hdr = strip_c(vault_hdr_path.read_text(encoding="utf-8"))
        if "PM_BACKUP_INDEX_LEN" in vault_hdr or "backup_index" in vault_hdr:
            errors.append("password_vault.h: backup index ID bitmask must be removed")
        if not re.search(r"#\s*define\s+PM_KV_ERR_FULL\b", vault_hdr):
            errors.append("password_vault.h: missing PM_KV_ERR_FULL storage-full signal")
        if not re.search(r"\bpm_vault_snapshot_name_list\s*\(", vault_hdr):
            errors.append("password_vault.h: missing single-scan snapshot name-list helper")
    else:
        errors.append("missing password_vault.h")

    vault = strip_c(vault_path.read_text(encoding="utf-8"))
    if re.search(r"\bpm_record_key\b", vault):
        errors.append("password_vault.c: pm_record_key must not exist in the name-key storage path")
    if not re.search(r"\bkv_iterate\b", vault):
        errors.append("password_vault.c: must enumerate name keys via kv_iterate")
    for legacy in ("pm_id_is_valid", "pm_find_free_id", "PM_ID_MIN", "PM_ID_MAX",
                   "pm_vault_resolve_id", "pm_vault_require_unique_ids",
                   "pm_vault_backup_index", "pm_backup_index",
                   "pm_vault_presence", "pm_vault_get_name"):
        if re.search(r"\b" + legacy + r"\b", vault):
            errors.append(f"password_vault.c: legacy ID symbol {legacy} must be removed")
    functions = _extract_functions(vault)
    for needed in ("pm_vault_setup", "pm_vault_manage_update", "pm_vault_manage_delete"):
        body = functions.get(needed)
        if body is None:
            errors.append(f"password_vault.c: missing {needed}")
        elif "pm_vault_require_integrity" not in body:
            errors.append(
                f"password_vault.c: {needed} must fail closed on ambiguous/malformed name keys"
            )
    setup_body = functions.get("pm_vault_setup")
    if setup_body is not None and (
        "PM_KV_ERR_FULL" not in setup_body or "PM_ERR_FULL" not in setup_body
    ):
        errors.append("password_vault.c: pm_vault_setup must map PM_KV_ERR_FULL to PM_ERR_FULL")
    lookup_body = functions.get("pm_vault_manage_lookup")
    if lookup_body is None or "pm_vault_resolve_name" not in lookup_body:
        errors.append("password_vault.c: pm_vault_manage_lookup must resolve canonical names")
    add_keyed = functions.get("pm_vault_add_keyed")
    if add_keyed is None or "pm_vault_name_taken" not in add_keyed:
        errors.append(
            "password_vault.c: pm_vault_add_keyed must reject duplicate canonical names"
        )
    if not re.search(r"if\s*\(\s*old_present\s*>\s*0\s*\)", vault):
        errors.append(
            "password_vault.c: rename rollback must erase new key only when kv_exists(old) > 0"
        )
    forbidden_vault = re.compile(
        r"\b(?:pm_vault_unlock|vault_key|unlocked|aes_gcm_encrypt|aes_gcm_decrypt|"
        r"pbkdf2_sha256|kv_write|kv_erase|random_bytes)\b"
    )
    for func in ("pm_vault_read_raw_meta", "pm_vault_read_raw_record",
                 "pm_vault_snapshot_name_list", "pm_vault_name_list_len",
                 "pm_vault_read_name_list"):
        body = functions.get(func)
        if body is None:
            errors.append(f"password_vault.c: missing {func}")
        elif forbidden_vault.search(body):
            errors.append(f"password_vault.c: {func} must not unlock, decrypt or write storage")

    manager_path = root / "components" / "password_manager" / "password_manager.c"
    manager_hdr_path = root / "components" / "password_manager" / "include" / "password_manager.h"
    if not manager_path.is_file() or not manager_hdr_path.is_file():
        errors.append("missing password_manager.c/.h")
    else:
        manager = strip_c(manager_path.read_text(encoding="utf-8"))
        manager_hdr = strip_c(manager_hdr_path.read_text(encoding="utf-8"))
        if ".kv_iterate = esp_kv_iterate" not in manager:
            errors.append("password_manager.c: must wire the NVS key iterator")
        if "ESP_ERR_NVS_NOT_ENOUGH_SPACE" not in manager or "PM_KV_ERR_FULL" not in manager:
            errors.append("password_manager.c: must map storage-full writes to PM_KV_ERR_FULL")
        if not re.search(r"\bpm_admin_execute\s*\(\s*&s_vault", manager):
            errors.append("password_manager.c: must execute admin frames against s_vault")
        if not re.search(r"\bpassword_manager_admin_command\b", manager_hdr) or not re.search(
            r"\bpassword_manager_admin_result\b", manager_hdr
        ):
            errors.append("password_manager.h: missing admin command/result API")
        if re.search(r"\bpassword_manager_backup_index\b|\bPM_BACKUP_INDEX", manager + manager_hdr):
            errors.append("password_manager: legacy backup index API must be removed")
        if not re.search(r"\bs_admin_result\b", manager):
            errors.append("password_manager.c: missing latest admin result storage")
        if "s_vault_mutex" not in manager or "s_admin_mutex" not in manager:
            errors.append("password_manager.c: missing vault/admin synchronization")

    if backup_path.is_file():
        backup_code = strip_c(backup_path.read_text(encoding="utf-8"))
        if re.search(r"\b(?:kv_write|kv_erase|pm_vault_unlock|aes_gcm_decrypt|"
                     r"pbkdf2_sha256|vault_key|unlocked)\b", backup_code):
            errors.append("password_backup.c: backup model must be read-only and crypto-free")
        if "pm_vault_snapshot_name_list" not in backup_code:
            errors.append("password_backup.c: kind 1 must use the single-scan snapshot helper")
        if "pm_vault_read_name_list" in backup_code or "pm_vault_name_list_len" in backup_code:
            errors.append("password_backup.c: kind 1 must not repeat length+read scans")
        if "pm_backup_require_meta" in backup_code:
            errors.append("password_backup.c: SELECT must not add redundant metadata reads")
        if "malloc" not in backup_code or "free" not in backup_code:
            errors.append("password_backup.c: snapshots must be dynamically owned/freed")
        backup_functions = _extract_functions(backup_code)
        init_body = backup_functions.get("pm_backup_session_init")
        if init_body is None or "memset" not in init_body or (
            "free" in init_body or "magic" in init_body or
            "pm_backup_session_clear" in init_body
        ):
            errors.append(
                "password_backup.c: first-time init must zero without reading/freeing prior bytes"
            )
        clear_body = backup_functions.get("pm_backup_session_clear")
        if clear_body is None or "free" not in clear_body or "memset" not in clear_body:
            errors.append("password_backup.c: clear must wipe/free owned snapshot and zero")
    else:
        errors.append("missing password_backup.c")

    # GUI/picker contracts: names only, no ID selection or fixed ID allocation.
    gui_path = root / "components" / "display" / "keyboard_gui_passwords.c"
    picker_src = root / "components" / "password_manager" / "password_picker_policy.c"
    picker_hdr = root / "components" / "password_manager" / "include" / "password_picker_policy.h"
    if not gui_path.is_file():
        errors.append("missing keyboard_gui_passwords.c")
    else:
        gui_raw = gui_path.read_text(encoding="utf-8")
        gui = strip_c(gui_raw)
        for forbidden in ("gui->id", "entry->id", "password_gui_parse_id",
                          "PM_ID_MAX", "PM_ID_MIN", "pm_picker_confirm(&gui->picker, gui->entries, gui->entry_count, &id)"):
            if forbidden in gui:
                errors.append(f"keyboard_gui_passwords.c: forbidden numeric ID symbol {forbidden}")
        for pattern in (r"ID\s*%", r"ID 1-99", r"Saved ID", r"Typing ID", r"Typed ID",
                        r"Delete ID", r"Deleted ID", r"Password ID", r"ID to delete",
                        r"ID not found", r"Vault full \(99 ID"):
            if re.search(pattern, gui_raw):
                errors.append(f"keyboard_gui_passwords.c: forbidden ID UI string pattern {pattern}")
        if "password_manager_count" not in gui:
            errors.append("keyboard_gui_passwords.c: must size the name list dynamically via count")
        if "PM_ID_MAX" in gui_raw:
            errors.append("keyboard_gui_passwords.c: fixed PM_ID_MAX allocation must be removed")
        gui_functions = _extract_functions(gui)
        unselected_body = gui_functions.get("password_gui_handle_unselected_list")
        if unselected_body is None or "list_loaded" not in unselected_body:
            errors.append(
                "keyboard_gui_passwords.c: Enter on empty/failed list must preserve load errors"
            )
        for action_name in ("password_gui_action_input", "password_gui_action_picker",
                            "password_gui_action_delete"):
            action_body = gui_functions.get(action_name)
            if action_body is None or "password_gui_handle_unselected_list" not in action_body:
                errors.append(
                    f"keyboard_gui_passwords.c: {action_name} must use the guarded empty-list helper"
                )
            elif '"No saved passwords"' in action_body:
                errors.append(
                    f"keyboard_gui_passwords.c: {action_name} must not overwrite load errors"
                )
        load_body = gui_functions.get("password_gui_load_entries")
        if load_body is None or "list_loaded = true" not in load_body:
            errors.append("keyboard_gui_passwords.c: load_entries must record successful loads")

        # Graphical widget conventions: real textareas/checkboxes/buttons and
        # masked password inputs, not text-only pseudo-dialogs.
        for widget_call in ("lv_textarea_create", "lv_checkbox_create",
                            "lv_button_create", "lv_textarea_set_password_mode"):
            if widget_call not in gui:
                errors.append(
                    f"keyboard_gui_passwords.c: graphical forms must use {widget_call}"
                )
        field_row_body = _c_function_body(gui, "password_gui_make_field_row")
        input_box_body = _c_function_body(gui, "password_gui_make_input_box")
        if (field_row_body is None or input_box_body is None or
                "password_gui_make_input_box" not in field_row_body or
                "password_gui_make_textarea" not in input_box_body):
            errors.append(
                "keyboard_gui_passwords.c: masked field rows must use a real masked textarea"
            )
        checkbox_maker_body = gui_functions.get("password_gui_make_checkbox")
        if (checkbox_maker_body is None or
                not re.search(
                    r"lv_obj_set_style_pad_all\s*\(\s*cb\s*,\s*0\s*,\s*"
                    r"LV_PART_INDICATOR\s*\)",
                    checkbox_maker_body)):
            errors.append(
                "keyboard_gui_passwords.c: checkbox indicator padding must be zero "
                "(prevents the 10 px marker clipping in 13 px rows)"
            )
        if not re.search(
                r"password_gui_make_checkbox\s*\([^;]*PW_FORM_CHECKBOX_HEIGHT_PX",
                gui):
            errors.append(
                "keyboard_gui_passwords.c: charset checkbox rows must use "
                "PW_FORM_CHECKBOX_HEIGHT_PX"
            )

        # Deferred auth: Add/Delete must open their form/list first.
        reset_body = _c_function_body(gui, "password_gui_reset_flow")
        if reset_body is None:
            errors.append("keyboard_gui_passwords.c: missing password_gui_reset_flow")
        else:
            for forbidden_call in ("password_manager_unlock",
                                   "password_manager_setup_local"):
                if re.search(r"\b" + forbidden_call + r"\s*\(", reset_body):
                    errors.append(
                        "keyboard_gui_passwords.c: reset_flow must not authenticate eagerly"
                    )
            if not re.search(
                    r"case\s+PW_GUI_ADD\s*:\s*gui->state\s*=\s*ADD_STATE_FORM\s*;",
                    reset_body):
                errors.append(
                    "keyboard_gui_passwords.c: Add must start on the form, not auth"
                )
            if not re.search(
                    r"case\s+PW_GUI_DELETE\s*:\s*gui->state\s*=\s*DELETE_STATE_SELECT\s*;",
                    reset_body):
                errors.append(
                    "keyboard_gui_passwords.c: Delete must start on the record list, not auth"
                )
        load_select_body = _c_function_body(gui, "password_gui_load_select")
        if load_select_body is None:
            errors.append("keyboard_gui_passwords.c: missing password_gui_load_select")
        else:
            for forbidden_call in ("password_manager_unlock",
                                   "password_manager_setup_local"):
                if re.search(r"\b" + forbidden_call + r"\s*\(", load_select_body):
                    errors.append(
                        "keyboard_gui_passwords.c: load_select must not authenticate eagerly"
                    )
            if ("DELETE_STATE_UNLOCK" in load_select_body or
                    not re.search(
                        r"if\s*\(\s*gui->mode\s*==\s*PW_GUI_DELETE\s*\)\s*\{\s*"
                        r"gui->state\s*=\s*DELETE_STATE_SELECT\s*;\s*\}\s*else\s*"
                        r"\{\s*gui->state\s*=\s*INPUT_STATE_SELECT\s*;\s*\}",
                        load_select_body)):
                errors.append(
                    "keyboard_gui_passwords.c: load_select must open the Delete "
                    "selection list (DELETE_STATE_SELECT), not auth"
                )
        prepare_body = _c_function_body(gui, "password_gui_prepare")
        if (prepare_body is None or "password_gui_load_select" not in prepare_body or
                not re.search(r"PW_GUI_INPUT\s*\|\|\s*mode\s*==\s*PW_GUI_DELETE",
                              prepare_body)):
            errors.append(
                "keyboard_gui_passwords.c: prepare must route Delete through load_select"
            )
        if "password_manager_is_unlocked" not in gui:
            errors.append(
                "keyboard_gui_passwords.c: vault operations must reuse visit unlock state"
            )

        # Lock audit: vault locking may only happen in the Password-visit
        # navigation hook or an explicit lock helper called by it.
        nav_name = "keyboard_gui_passwords_on_menu_navigate"
        nav_hook_body = gui_functions.get(nav_name)
        direct_lock_callers = {
            name for name, body in gui_functions.items()
            if re.search(r"\bpassword_manager_lock\s*\(", body)
        }
        if nav_hook_body is None:
            errors.append(
                "keyboard_gui_passwords.c: missing Password visit navigation hook"
            )
        else:
            if "password_gui_item_in_visit" not in nav_hook_body:
                errors.append(
                    "keyboard_gui_passwords.c: visit navigation hook must classify "
                    "Password screens"
                )
            lock_helpers = {
                name for name in direct_lock_callers
                if name != nav_name and
                re.search(r"\b" + re.escape(name) + r"\s*\(", nav_hook_body)
            }
            stray_lock_callers = direct_lock_callers - {nav_name} - lock_helpers
            if stray_lock_callers:
                errors.append(
                    "keyboard_gui_passwords.c: password_manager_lock may only run in "
                    "keyboard_gui_passwords_on_menu_navigate or a helper it calls "
                    "(found: " + ", ".join(sorted(stray_lock_callers)) + ")"
                )
            lock_targets = ["password_manager_lock"] + sorted(lock_helpers)

            def nav_block_locks(body):
                return any(
                    re.search(r"\b" + re.escape(target) + r"\s*\(", body)
                    for target in lock_targets
                )

            nav_blocks = _find_if_blocks(nav_hook_body)

            def nav_cond(block):
                return re.sub(r"\s+", "", block["cond"])

            route_block = next(
                (block for block in nav_blocks if nav_cond(block) == "to_in"),
                None,
            )
            entry_block = None
            if route_block is not None:
                entry_block = next(
                    (block for block in _find_if_blocks(route_block["then_body"])
                     if nav_cond(block) == "!from_in"),
                    None,
                )
            if (route_block is None or entry_block is None or
                    not nav_block_locks(entry_block["then_body"])):
                errors.append(
                    "keyboard_gui_passwords.c: visit nav hook must lock when entering "
                    "a Password visit"
                )
            exit_block = next(
                (block for block in nav_blocks
                 if nav_cond(block) == "from_in&&s_password_visit_active"),
                None,
            )
            if exit_block is None or not nav_block_locks(exit_block["then_body"]):
                errors.append(
                    "keyboard_gui_passwords.c: visit nav hook must lock in the "
                    "Password-menu exit branch (leave/timeout)"
                )

        # #85 layout/UI redesign invariants: no permanent footer hint,
        # contextual status, compact mode-only buttons, Enter/Esc semantics,
        # separated label/input blocks and composed list row cards.
        layout_path = root / "components" / "display" / "include" / "password_layout.h"
        layout_raw = layout_path.read_text(encoding="utf-8") if layout_path.is_file() else ""
        if not layout_raw:
            errors.append("missing password_layout.h")
        if "PW_FOOTER" in layout_raw or "PW_FOOTER" in gui:
            errors.append("password UI: permanent footer budget/constant must be removed")
        if "footer_label" in gui or "footer_label" in gui_raw:
            errors.append("keyboard_gui_passwords.c: permanent footer label must be removed")
        hint_re = re.compile(r'"[^"]*(?:Enter:|Esc:|Up/Dn|Tab:|Backspace:)[^"]*"')
        if hint_re.search(gui_raw):
            errors.append("keyboard_gui_passwords.c: static key-hint footer strings must be removed")
        if not re.search(r"lv_label_set_text\s*\(\s*gui->status_label\s*,", gui):
            errors.append("keyboard_gui_passwords.c: header status/page label must be rendered")
        format_status_body = gui_functions.get("password_gui_format_status", "")
        lockout_status_body = gui_functions.get("password_gui_format_lockout_status", "")
        if ("password_manager_lockout_remaining_s" not in format_status_body and
                "password_manager_lockout_remaining_s" not in lockout_status_body):
            errors.append("keyboard_gui_passwords.c: contextual status must include lockout remaining")
        if re.search(r'"[^"]*%s[^"]*Locked', gui_raw):
            errors.append(
                "keyboard_gui_passwords.c: lockout status must never be concatenated "
                "onto an error string"
            )
        if "inline_error_label" not in gui:
            errors.append(
                "keyboard_gui_passwords.c: single-field auth prompts need the inline "
                "error line while the header carries lockout"
            )
        for layout_token in ("PW_INLINE_ERROR_HEIGHT_PX",
                             "PW_INPUT_LOCAL_GAP_PX",
                             "PW_AUTH_WITH_ERROR_HEIGHT_PX"):
            if layout_token not in layout_raw:
                errors.append(
                    "password_layout.h: inline-error/local-stack budget constant missing: "
                    + layout_token
                )
        create_body = gui_functions.get("password_gui_create", "")
        if "PW_INLINE_ERROR_HEIGHT_PX" not in create_body:
            errors.append(
                "keyboard_gui_passwords.c: inline error label must use "
                "PW_INLINE_ERROR_HEIGHT_PX"
            )
        selected_local_body = gui_functions.get("password_gui_render_selected_local", "")
        if ("PW_INPUT_LOCAL_GAP_PX" not in selected_local_body or
                "lv_obj_set_style_pad_row" not in selected_local_body):
            errors.append(
                "keyboard_gui_passwords.c: Input/Picker local stack must use the "
                "compact 2 px gap"
            )
        for status_token in ("Wrong password", "Vault not set up", "Storage error",
                             "Locked %us", "Please wait", "Failed", "Saved",
                             "Deleted %s", "Typing %s failed"):
            if status_token not in gui_raw:
                errors.append(
                    f"keyboard_gui_passwords.c: contextual status string missing: {status_token}"
                )
        render_body = gui_functions.get("password_gui_render", "")
        if "password_gui_format_status" not in render_body:
            errors.append("keyboard_gui_passwords.c: render must surface contextual status")
        if "password_gui_render_inline_error" not in render_body:
            errors.append(
                "keyboard_gui_passwords.c: unlock render must surface inline errors"
            )
        for state_name in ("ADD_STATE_UNLOCK", "DELETE_STATE_UNLOCK",
                           "INPUT_STATE_LOCAL", "PICKER_STATE_LOCAL"):
            state_match = re.search(
                rf"case\s+{state_name}:(.*?)break;", render_body, re.S
            )
            if (state_match is None or
                    "password_gui_render_inline_error" not in state_match.group(1)):
                errors.append(
                    "keyboard_gui_passwords.c: single-field state must render the "
                    "inline error: " + state_name
                )
        perform_delete_body = gui_functions.get("password_gui_perform_delete", "")
        perform_delete_raw = _extract_functions(gui_raw).get(
            "password_gui_perform_delete", ""
        )
        marker_re = re.compile(
            r"deleted\[cut\]\s*=\s*'\.';\s*"
            r"deleted\[cut\s*\+\s*1u?\]\s*=\s*'\.';"
        )
        if ("PW_DELETED_NAME_MAX_CHARS" not in perform_delete_body or
                marker_re.search(perform_delete_raw) is None):
            errors.append(
                "keyboard_gui_passwords.c: long deleted names must show an explicit "
                "truncation marker within the header budget"
            )
        if "deleted[9]" in perform_delete_body:
            errors.append(
                "keyboard_gui_passwords.c: silent 9-byte Deleted truncation must be replaced"
            )
        if "password_gui_format_list_page" not in gui:
            errors.append("keyboard_gui_passwords.c: list header must carry the page/position cue")

        for forbidden in ("confirm_buttons", "auth_buttons", "confirm_delete_btn",
                          "confirm_cancel_btn", "auth_primary_btn", "auth_cancel_btn",
                          "form_add_row", "form_manual_add_row",
                          "password_gui_render_auth_buttons", "auth_focus",
                          "delete_confirm_cancel", "PM_SETUP_FOCUS_ADD",
                          "PW_CONFIRM_BUTTON_HEIGHT_PX"):
            if forbidden in gui or forbidden in gui_raw:
                errors.append(
                    "keyboard_gui_passwords.c: removed action-button/legacy state remains: "
                    + forbidden
                )
        action_label_re = re.compile(
            r'lv_label_set_text\s*\([^;]*"(?:Add password|Save|Unlock|Cancel|Continue)"'
        )
        if action_label_re.search(gui_raw):
            errors.append("keyboard_gui_passwords.c: action button labels must be removed")
        button_calls = re.findall(r"password_gui_make_button\s*\(([^;]*?)\)\s*;", gui, re.S)
        if len(button_calls) != 2:
            errors.append("keyboard_gui_passwords.c: only the two mode selector buttons may remain")
        for args in button_calls:
            if ("PW_CONTENT_WIDTH_PX" in args or
                    "PW_FORM_MODE_SEG_WIDTH_PX" not in args or
                    "PW_FORM_MODE_SEG_HEIGHT_PX" not in args):
                errors.append(
                    "keyboard_gui_passwords.c: buttons must be compact mode segments, "
                    "not full-width"
                )
        if len(_call_matches(gui, "lv_button_create")) != 1:
            errors.append(
                "keyboard_gui_passwords.c: button creation must stay centralized/compact"
            )
        if "PW_FORM_MODE_GAP_PX" not in create_body or "PW_FORM_MODE_SEG_WIDTH_PX" not in create_body:
            errors.append(
                "keyboard_gui_passwords.c: mode selector must be a balanced segmented control"
            )

        form_action_body = gui_functions.get("password_gui_action_form", "")
        if ("password_gui_prepare_name" not in form_action_body or
                "password_gui_commit_add" not in form_action_body):
            errors.append("keyboard_gui_passwords.c: Enter must submit the Add form")
        if "switch" in form_action_body or "PM_SETUP_FOCUS_ADD" in form_action_body:
            errors.append(
                "keyboard_gui_passwords.c: Add form Enter must submit, not focus-toggle"
            )
        escape_body = gui_functions.get("keyboard_gui_passwords_handle_escape", "")
        if ("ADD_STATE_FORM" not in escape_body or
                "DELETE_STATE_CONFIRM" not in escape_body or
                "password_gui_reset_flow" not in escape_body or
                "password_gui_delete_cancel" not in escape_body):
            errors.append(
                "keyboard_gui_passwords.c: Escape must discard form edits and "
                "cancel delete confirmation"
            )
        form_input_body = gui_functions.get("password_gui_handle_form_input", "")
        if ("pm_setup_toggle_focus" not in form_input_body or
                "pm_setup_adjust_length" not in form_input_body):
            errors.append(
                "keyboard_gui_passwords.c: form navigation must keep checkbox/length controls"
            )
        setup_policy_path = root / "components" / "password_manager" / "password_setup_policy.c"
        setup_policy_hdr = root / "components" / "password_manager" / "include" / "password_setup_policy.h"
        if ("PM_SETUP_FOCUS_ADD" in setup_policy_path.read_text(encoding="utf-8") or
                "PM_SETUP_FOCUS_ADD" in setup_policy_hdr.read_text(encoding="utf-8")):
            errors.append("password_setup_policy: dead Add action-row focus must be removed")

        label_cell_body = gui_functions.get("password_gui_make_label_cell", "")
        if (field_row_body is None or
                "password_gui_make_label_cell" not in field_row_body or
                "password_gui_make_input_box" not in field_row_body or
                "LV_OPA_TRANSP" not in field_row_body):
            errors.append(
                "keyboard_gui_passwords.c: field rows must separate label cell and inset input box"
            )
        if ("PW_COLOR_CARD" not in label_cell_body or
                "PW_FIELD_BORDER_PX" not in input_box_body or
                "password_gui_make_textarea" not in input_box_body):
            errors.append(
                "keyboard_gui_passwords.c: label/input visual separation styling missing"
            )
        if "PW_FIELD_LABEL_GAP_PX" not in gui:
            errors.append("keyboard_gui_passwords.c: label/input gap constant must be used")

        list_row_body = gui_functions.get("password_gui_make_list_row", "")
        style_list_body = gui_functions.get("password_gui_style_list_row", "")
        for token in ("PW_LIST_ROW_RADIUS_PX", "PW_LIST_ROW_ACCENT_WIDTH_PX",
                      "PW_LIST_ROW_CUE_WIDTH_PX", "PW_LIST_ROW_INNER_GAP_PX",
                      "PW_LIST_ROW_INNER_WIDTH_PX", "PW_LIST_LABEL_WIDTH_PX"):
            if token not in list_row_body:
                errors.append(f"keyboard_gui_passwords.c: list row card must use {token}")
        if ("list_row_accents" not in style_list_body or
                "list_row_cues" not in style_list_body or
                "PW_COLOR_TEXT" not in style_list_body or
                "PW_COLOR_ACCENT" not in style_list_body):
            errors.append(
                "keyboard_gui_passwords.c: list selected/leading/right-cue styling missing"
            )
        if not re.search(
                r"#define\s+PW_CONTENT_HEIGHT_PX[\s\S]*?"
                r"LCD_HEIGHT\s*-\s*2u\s*\*\s*PW_SCREEN_PAD_PX\s*-\s*"
                r"PW_HEADER_HEIGHT_PX",
                layout_raw):
            errors.append(
                "password_layout.h: content height must reclaim the footer space "
                "(LCD - pads - header)"
            )
        if "_Static_assert(PW_CONTENT_HEIGHT_PX == 59u" not in layout_raw:
            errors.append("password_layout.h: content height must be 59 px")
        if "PW_FIELD_LABEL_GAP_PX >= 4u" not in layout_raw:
            errors.append("password_layout.h: label/input gap must be at least 4 px")

        # #95 typography invariants: every text control uses a bundled font
        # whose line height leaves vertical padding inside its control; the
        # header title/status, form controls, inline error and length control
        # use the compact fonts selected in password_layout.h.
        for const_decl in (
                "#define PW_FONT_8_LINE_HEIGHT_PX      10u",
                "#define PW_FONT_10_LINE_HEIGHT_PX     11u",
                "#define PW_TEXT_TARGET_PAD_Y_PX       2u",
                "#define PW_HEADER_TITLE_LINE_HEIGHT_PX PW_FONT_10_LINE_HEIGHT_PX",
                "#define PW_HEADER_STATUS_LINE_HEIGHT_PX PW_FONT_8_LINE_HEIGHT_PX",
                "#define PW_LIST_ROW_LINE_HEIGHT_PX    PW_FONT_10_LINE_HEIGHT_PX",
                "#define PW_FIELD_LINE_HEIGHT_PX       PW_FONT_10_LINE_HEIGHT_PX",
                "#define PW_CARD_LINE_HEIGHT_PX        PW_FONT_10_LINE_HEIGHT_PX",
                "#define PW_INLINE_ERROR_LINE_HEIGHT_PX PW_FONT_8_LINE_HEIGHT_PX",
                "#define PW_FORM_NAME_LINE_HEIGHT_PX   PW_FONT_8_LINE_HEIGHT_PX",
                "#define PW_FORM_MODE_LINE_HEIGHT_PX   PW_FONT_8_LINE_HEIGHT_PX",
                "#define PW_FORM_CHECKBOX_LINE_HEIGHT_PX PW_FONT_8_LINE_HEIGHT_PX",
                "#define PW_FORM_CHECKBOX_PAD_ALL_PX   1u",
                "#define PW_FORM_LENGTH_LINE_HEIGHT_PX PW_FONT_10_LINE_HEIGHT_PX",
        ):
            if const_decl not in layout_raw:
                errors.append(
                    "password_layout.h: missing #95 font/padding constant: "
                    + const_decl
                )
        def layout_has_define(name, value):
            return re.search(
                r"(?m)^#define\s+" + re.escape(name) + r"\s+" +
                re.escape(value) + r"\s*$", layout_raw
            ) is not None

        for name, value in (
                ("PW_INLINE_ERROR_PAD_Y_PX", "PW_TEXT_TARGET_PAD_Y_PX"),
                ("PW_INLINE_ERROR_HEIGHT_PX", "14u"),
                ("PW_FORM_MODE_FOCUS_BORDER_PX", "1u"),
        ):
            if not layout_has_define(name, value):
                errors.append(
                    "password_layout.h: missing/incorrect #95 define: "
                    f"{name} {value}"
                )
        if re.search(
                r"_Static_assert\s*\(\s*PW_INLINE_ERROR_HEIGHT_PX\s*>=\s*"
                r"PW_INLINE_ERROR_LINE_HEIGHT_PX\s*\+\s*2u\s*\*\s*"
                r"PW_INLINE_ERROR_PAD_Y_PX\s*,",
                layout_raw) is None:
            errors.append(
                "password_layout.h: inline error height/padding assertion missing"
            )
        if re.search(
                r"_Static_assert\s*\(\s*PW_FORM_MODE_SEG_HEIGHT_PX\s*-\s*"
                r"2u\s*\*\s*PW_FORM_MODE_FOCUS_BORDER_PX\s*>=\s*"
                r"PW_FONT_8_LINE_HEIGHT_PX\s*\+\s*2u\s*,",
                layout_raw) is None:
            errors.append(
                "password_layout.h: focused mode border content assertion missing"
            )
        if re.search(
                r"lv_obj_set_style_border_width\s*\(\s*btn\s*,\s*"
                r"focused\s*\?\s*PW_FORM_MODE_FOCUS_BORDER_PX\s*:\s*0\s*,"
                r"\s*0\s*\)",
                gui) is None:
            errors.append(
                "keyboard_gui_passwords.c: mode focus border must use "
                "PW_FORM_MODE_FOCUS_BORDER_PX"
            )
        for assert_msg in (
                "Header title must have vertical padding inside the header",
                "Header status/page cue must have vertical padding inside the header",
                "List row name/cue must have vertical padding inside the row border",
                "Field input text must have vertical padding inside its border",
                "Field label cell text must have vertical padding inside the row",
                "Name card text must have vertical padding inside the card border",
                "Confirmation card text must have vertical padding inside the card border",
                "Message card text must have vertical padding inside the card border",
                "Inline error line must have vertical padding for its font",
                "Add form name input text must have vertical padding inside its border",
                "Mode segment labels must have vertical padding inside the segment",
                "Mode segment focused border must leave padding inside the segment",
                "Mode segment focused content must keep at least 1 px each side",
                "Checkbox row label and indicator must fit with vertical breathing room",
                "Checkbox indicator must not exceed the row height",
                "Length control text must have vertical padding inside its box",
                "Manual password field text must have vertical padding inside its box",
        ):
            if assert_msg not in layout_raw:
                errors.append(
                    "password_layout.h: missing #95 static assertion: "
                    + assert_msg
                )
        # No Password screen may use the oversized 12/14 px Montserrat fonts.
        for big_font in ("lv_font_montserrat_12", "lv_font_montserrat_14"):
            if big_font in gui:
                errors.append(
                    "keyboard_gui_passwords.c: oversized Password UI font "
                    + big_font
                )
        required_font_patterns = (
            ("header title Montserrat 10",
             r"password_gui_make_label\s*\(\s*header_inner\s*,\s*"
             r"&lv_font_montserrat_10\s*,\s*PW_COLOR_TEXT\s*,\s*"
             r"PW_HEADER_TITLE_WIDTH_PX\s*,\s*"
             r"PW_HEADER_TITLE_LINE_HEIGHT_PX\s*\)"),
            ("header status Montserrat 8",
             r"password_gui_make_label\s*\(\s*header_inner\s*,\s*"
             r"&lv_font_montserrat_8\s*,\s*PW_COLOR_MUTED\s*,\s*"
             r"PW_HEADER_STATUS_WIDTH_PX\s*,\s*"
             r"PW_HEADER_STATUS_LINE_HEIGHT_PX\s*\)"),
            ("inline error Montserrat 8",
             r"password_gui_make_label\s*\(\s*gui->content\s*,\s*"
             r"&lv_font_montserrat_8\s*,\s*PW_COLOR_ACCENT\s*,\s*"
             r"PW_CONTENT_WIDTH_PX\s*,\s*"
             r"PW_INLINE_ERROR_HEIGHT_PX\s*\)"),
            ("Generate segment label Montserrat 8",
             r"gui->form_gen_btn\s*,\s*&lv_font_montserrat_8\s*,\s*"
             r"PW_COLOR_TEXT\s*,\s*PW_FORM_MODE_SEG_WIDTH_PX\s*,\s*"
             r"PW_FORM_MODE_LINE_HEIGHT_PX"),
            ("Manual segment label Montserrat 8",
             r"gui->form_manual_btn\s*,\s*&lv_font_montserrat_8\s*,\s*"
             r"PW_COLOR_TEXT\s*,\s*PW_FORM_MODE_SEG_WIDTH_PX\s*,\s*"
             r"PW_FORM_MODE_LINE_HEIGHT_PX"),
            ("Length label Montserrat 10",
             r"gui->form_length_row\s*,\s*&lv_font_montserrat_10\s*,\s*"
             r"PW_COLOR_TEXT\s*,\s*"
             r"PW_FORM_OPTIONS_WIDTH_PX\s*-\s*2\s*\*\s*"
             r"\(\s*PW_FIELD_INPUT_PAD_PX\s*\+\s*PW_FIELD_BORDER_PX\s*\)"
             r"\s*,\s*PW_FORM_LENGTH_LINE_HEIGHT_PX"),
        )
        for label, pattern in required_font_patterns:
            if re.search(pattern, gui) is None:
                errors.append(
                    f"keyboard_gui_passwords.c: {label} assignment missing"
                )
        if re.search(
                r"lv_obj_set_style_text_font\s*\(\s*cb\s*,\s*"
                r"&lv_font_montserrat_8\s*,\s*LV_PART_INDICATOR\s*\)",
                gui) is None or re.search(
                r"lv_obj_set_style_text_font\s*\(\s*cb\s*,\s*"
                r"&lv_font_montserrat_8\s*,\s*0\s*\)", gui) is None:
            errors.append(
                "keyboard_gui_passwords.c: checkbox label/indicator must use "
                "Montserrat 8"
            )
        if (re.search(
                r"lv_obj_set_style_pad_all\s*\(\s*cb\s*,\s*"
                r"PW_FORM_CHECKBOX_PAD_ALL_PX\s*,\s*0\s*\)", gui) is None):
            errors.append(
                "keyboard_gui_passwords.c: checkbox row padding must use "
                "PW_FORM_CHECKBOX_PAD_ALL_PX"
            )
        if (re.search(
                r"lv_obj_set_style_pad_top\s*\(\s*gui->inline_error_label\s*,"
                r"\s*PW_INLINE_ERROR_PAD_Y_PX\s*,\s*0\s*\)", gui) is None or
                re.search(
                r"lv_obj_set_style_pad_bottom\s*\(\s*gui->inline_error_label"
                r"\s*,\s*PW_INLINE_ERROR_PAD_Y_PX\s*,\s*0\s*\)",
                gui) is None):
            errors.append(
                "keyboard_gui_passwords.c: inline error label must use "
                "PW_INLINE_ERROR_PAD_Y_PX vertical padding"
            )
        for field_call in (
                r"PW_FORM_NAME_ROW_HEIGHT_PX[\s\S]*?"
                r"PW_FORM_NAME_LABEL_GAP_PX\s*,\s*false\s*,\s*"
                r"&lv_font_montserrat_8\s*,\s*PW_FORM_NAME_LINE_HEIGHT_PX",
                r"PW_FIELD_ROW_HEIGHT_PX[\s\S]*?PW_FIELD_LABEL_GAP_PX\s*,\s*"
                r"true\s*,\s*&lv_font_montserrat_10\s*,\s*"
                r"PW_FIELD_LINE_HEIGHT_PX",
                r"PW_FORM_MANUAL_ROW_HEIGHT_PX[\s\S]*?"
                r"PW_FORM_MANUAL_LABEL_GAP_PX\s*,\s*true\s*,\s*"
                r"&lv_font_montserrat_10\s*,\s*PW_FIELD_LINE_HEIGHT_PX",
        ):
            if re.search(field_call, gui) is None:
                errors.append(
                    "keyboard_gui_passwords.c: field row font/line-height "
                    "wiring missing"
                )
        sdkconfig_path = root / "sdkconfig"
        if not sdkconfig_path.is_file():
            errors.append("missing sdkconfig")
        else:
            sdkconfig_text = sdkconfig_path.read_text(encoding="utf-8")
            for en in ("CONFIG_LV_FONT_MONTSERRAT_8=y",
                       "CONFIG_LV_FONT_MONTSERRAT_10=y"):
                if en not in sdkconfig_text:
                    errors.append(
                        "sdkconfig: Password UI font must stay enabled: " + en
                    )

    if not picker_src.is_file() or not picker_hdr.is_file():
        errors.append("missing password_picker_policy.c/.h")
    else:
        ps = strip_c(picker_src.read_text(encoding="utf-8"))
        ph = strip_c(picker_hdr.read_text(encoding="utf-8"))
        for legacy in ("out_id", ".id", "uint8_t id"):
            if legacy in ps or legacy in ph:
                errors.append(f"password_picker_policy: legacy ID selector {legacy} must be removed")
        if "pm_name_canonical_compare" not in ps:
            errors.append("password_picker_policy.c: must sort by canonical name")
        if "const pm_entry_t **" not in ph:
            errors.append("password_picker_policy.h: confirm must return the selected entry")

def check_ble_power_and_fsm_invariants(root, errors):
    policy_h = root / "components" / "ble" / "include" / "ble_recovery_policy.h"
    policy_c = root / "components" / "ble" / "ble_recovery_policy.c"
    seq_h = root / "components" / "ble" / "include" / "ble_adv_sequencer.h"
    seq_c = root / "components" / "ble" / "ble_adv_sequencer.c"
    gap_path = root / "components" / "ble" / "ble_gap.c"
    pwr_path = root / "components" / "pwr_mgmt" / "ble_power_mgmt.c"
    idle_path = root / "components" / "pwr_mgmt" / "idle_detection.c"
    device_path = root / "components" / "ble" / "ble_device.c"
    hal_h = root / "components" / "ble" / "include" / "hal_ble.h"

    all_paths = (policy_h, policy_c, seq_h, seq_c, gap_path, pwr_path,
                 idle_path, device_path, hal_h)
    for path in all_paths:
        if not path.is_file():
            errors.append(f"missing {path}")
    if not all(path.is_file() for path in all_paths):
        return

    policy_c_raw = policy_c.read_text(encoding="utf-8")
    policy_h_raw = policy_h.read_text(encoding="utf-8")
    seq_c_raw = seq_c.read_text(encoding="utf-8")
    seq_h_raw = seq_h.read_text(encoding="utf-8")
    policy_c_code = strip_c(policy_c_raw)
    policy_h_code = strip_c(policy_h_raw)
    seq_c_code = strip_c(seq_c_raw)
    seq_h_code = strip_c(seq_h_raw)
    gap_code = strip_c(gap_path.read_text(encoding="utf-8"))
    pwr_raw = pwr_path.read_text(encoding="utf-8")
    pwr_code = strip_c(pwr_raw)
    idle_code = strip_c(idle_path.read_text(encoding="utf-8"))
    device_raw = device_path.read_text(encoding="utf-8")
    device_code = strip_c(device_raw)
    hal_code = strip_c(hal_h.read_text(encoding="utf-8"))

    # Pure C policy/FSM and sequencer must not depend on ESP-IDF or firmware headers.
    for label, raw in (("ble_recovery_policy.c", policy_c_raw),
                       ("ble_recovery_policy.h", policy_h_raw),
                       ("ble_adv_sequencer.c", seq_c_raw),
                       ("ble_adv_sequencer.h", seq_h_raw)):
        for inc in re.findall(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]', raw, re.M):
            if re.search(r"^(?:esp_|freertos/|hal_|ble_gap|soc/|rom/)", inc) or inc in (
                "hal_ble.h", "ble_gap.h"
            ):
                errors.append(f"{label}: pure-C policy must not include firmware header {inc}")

    eval_body = _c_function_body(policy_c_code, "ble_power_policy_evaluate")
    if eval_body is None:
        errors.append("ble_recovery_policy.c: missing ble_power_policy_evaluate")
    else:
        if re.search(r"\b(?:connections_known|active_connections|keep_alive_for_connections)\b", eval_body):
            errors.append("ble_power_policy_evaluate: connection count must not gate power decisions")
        disable_match = re.search(r"plan->disable_ble\s*=\s*true\s*;", eval_body)
        if disable_match is None:
            errors.append("ble_power_policy_evaluate: missing unconditional disable_ble plan")
        else:
            tail = eval_body[disable_match.start():]
            if re.search(r"apply_adv_speed|apply_conn_params|keep_alive", tail):
                errors.append("ble_power_policy_evaluate: disabling path must not apply keepalive/params")

    if "ble_adv_fsm_dispatch" not in policy_c_code:
        errors.append("ble_recovery_policy.c: missing explicit FSM dispatch")
    if "BLE_ADV_STATE_RETRY_WAIT" not in policy_c_code:
        errors.append("ble_recovery_policy.c: missing explicit recovery FSM states")
    if "ble_adv_recovery_state_t" in policy_h_code:
        errors.append("ble_recovery_policy.h: legacy flag-based recovery state must be removed")

    # Monotonic 64-bit generation tokens: seeded init, skip-zero wrap, no ++ resets.
    if not re.search(r"uint64_t\s+generation\s*;", policy_h_code):
        errors.append("ble_recovery_policy.h: generation token must be uint64_t")
    if not re.search(r"uint64_t\s+token\s*;", policy_h_code):
        errors.append("ble_recovery_policy.h: event token must be uint64_t")
    if "ble_adv_fsm_init_seeded" not in policy_h_code or "ble_adv_fsm_init_seeded" not in policy_c_code:
        errors.append("ble_recovery_policy: missing seeded monotonic init")
    next_gen_body = _c_function_body(policy_c_code, "ble_adv_next_generation")
    if next_gen_body is None:
        errors.append("ble_recovery_policy.c: missing ble_adv_next_generation")
    else:
        if "token++" not in next_gen_body or "== 0" not in next_gen_body or "= 1" not in next_gen_body:
            errors.append("ble_adv_next_generation: wrap must skip 0")
    if re.search(r"generation\s*\+\+", policy_c_code):
        errors.append("ble_recovery_policy.c: generation increments must use ble_adv_next_generation")
    seeded_body = _c_function_body(policy_c_code, "ble_adv_fsm_init_seeded")
    if seeded_body is None or "generation_seed" not in seeded_body:
        errors.append("ble_recovery_policy.c: seeded init must preserve the generation seed")

    # Pure-C sequencer owns single-op admission, deferred claims and rebind-aware sync failure.
    for symbol in ("ble_adv_seq_init", "ble_adv_seq_event", "ble_adv_seq_retry_expired",
                   "ble_adv_seq_take_deferred_op", "ble_adv_seq_sync_fail",
                   "ble_adv_seq_async_done"):
        if symbol not in seq_h_code or symbol not in seq_c_code:
            errors.append(f"ble_adv_sequencer: missing {symbol}")
    for field in ("deferred_pending", "active_op", "active_op_token", "active_op_id", "next_op_id"):
        if field not in seq_h_code:
            errors.append(f"ble_adv_sequencer.h: missing sequencer field {field}")
    take_body = _c_function_body(seq_c_code, "ble_adv_seq_take_deferred_op")
    if take_body is None:
        errors.append("ble_adv_sequencer.c: missing take_deferred_op")
    else:
        if "seq->active_op != BLE_ADV_OP_NONE" not in take_body:
            errors.append("ble_adv_seq_take_deferred_op: must reject a second in-flight op")
        if "seq->deferred_pending = false" not in take_body or "seq->active_op_id" not in take_body:
            errors.append("ble_adv_seq_take_deferred_op: must atomically clear pending and record op id")
    sync_body = _c_function_body(seq_c_code, "ble_adv_seq_sync_fail")
    if sync_body is None:
        errors.append("ble_adv_sequencer.c: missing sync_fail")
    else:
        if "seq->active_op_id != op_id" not in sync_body:
            errors.append("ble_adv_seq_sync_fail: must verify launch op identity")
        if ".token = seq->fsm.generation" not in sync_body:
            errors.append("ble_adv_seq_sync_fail: must dispatch with current rebound generation")
    retry_seq_body = _c_function_body(seq_c_code, "ble_adv_seq_retry_expired")
    if retry_seq_body is None or "BLE_ADV_STATE_RETRY_WAIT" not in retry_seq_body:
        errors.append("ble_adv_seq_retry_expired: retry expiry must be limited to RETRY_WAIT")
    async_body = _c_function_body(seq_c_code, "ble_adv_seq_async_done")
    if async_body is None or "seq->active_op != op" not in async_body or "seq->active_op_token != seq->fsm.generation" not in async_body:
        errors.append("ble_adv_seq_async_done: stale/rebound op tokens must be validated")

    apply_body = _c_function_body(pwr_code, "apply_ble_profile")
    if apply_body is None:
        errors.append("ble_power_mgmt.c: missing apply_ble_profile")
    else:
        if re.search(r"\b(?:ble_get_connection_count|connections_known|active_connections|keep_alive_for_connections)\b", apply_body):
            errors.append("ble_power_mgmt.c: no active-connection query/keepalive branch allowed")
        disable_match = re.search(
            r"plan\.disable_ble[\s\S]*?deinit_ble_device\s*\(\s*\)\s*;[\s\S]*?return\s*;",
            apply_body,
        )
        if disable_match is None:
            errors.append("ble_power_mgmt.c: deinit must be unconditional and return before param updates")
        elif re.search(r"\bble_set_adv_speed\b|\bble_update_conn_params\b", disable_match.group(0)):
            errors.append("ble_power_mgmt.c: must not update adv/conn params after deinit")
    if "BLE deinit failed" not in pwr_raw or "sleep blocked" not in pwr_raw:
        errors.append("ble_power_mgmt.c: failed deinit must not be logged as disabled/sleep-safe")
    for table_name, expected_enabled in (("usb_profiles", "true"), ("battery_profiles", "false")):
        block_match = re.search(r"\b" + table_name + r"\s*\[\s*\]\s*=\s*\{([\s\S]*?)\};", pwr_code)
        if not block_match:
            errors.append(f"ble_power_mgmt.c: missing {table_name} initializer")
        else:
            long_match = re.search(r"\[\s*IDLE_STATE_LONG\s*\]\s*=\s*\{([^}]*)\}", block_match.group(1))
            if not long_match or not re.search(r"\.ble_enabled\s*=\s*" + expected_enabled + r"\b", long_match.group(1)):
                errors.append(f"ble_power_mgmt.c: {table_name} IDLE_STATE_LONG ble_enabled must be {expected_enabled}")

    # Deinit error aggregation, partial-init cleanup and sleep-safety tracking.
    if "bool ble_is_sleep_safe(void)" not in hal_code:
        errors.append("hal_ble.h: missing ble_is_sleep_safe helper declaration")
    sleep_safe_body = _c_function_body(device_code, "ble_is_sleep_safe")
    if sleep_safe_body is None or "s_ble_teardown_safe" not in sleep_safe_body:
        errors.append("ble_device.c: missing sleep-safe helper implementation")
    error_helper_body = _c_function_body(device_code, "ble_teardown_record_error")
    if error_helper_body is None or "first_error == ESP_OK" not in error_helper_body:
        errors.append("ble_device.c: teardown error aggregation must preserve the first error")

    begin_deinit_body = _c_function_body(device_code, "ble_hid_begin_deinit")
    if begin_deinit_body is None or "!ble_ready && !s_ble_partial_init" not in begin_deinit_body:
        errors.append("ble_hid_begin_deinit: must accept partial-init cleanup even when ble_ready is false")
    elif "s_ble_partial_init = true;" not in begin_deinit_body:
        errors.append("ble_hid_begin_deinit: must mark cleanup in progress as partial-init")

    teardown_body = _c_function_body(device_code, "ble_teardown_stack_locked")
    if teardown_body is None:
        errors.append("ble_device.c: missing shared ble_teardown_stack_locked helper")
    else:
        stage_order = (
            "ble_gap_recovery_deinit",
            "esp_ble_gap_stop_advertising",
            "esp_hidd_dev_deinit",
            "esp_bluedroid_disable",
            "esp_bluedroid_deinit",
            "esp_bt_controller_disable",
            "esp_bt_controller_deinit",
        )
        positions = []
        for stage in stage_order:
            pos = teardown_body.find(stage)
            if pos < 0:
                errors.append(f"ble_teardown_stack_locked: missing teardown stage {stage}")
            positions.append(pos)
        if all(pos >= 0 for pos in positions) and positions != sorted(positions):
            errors.append("ble_teardown_stack_locked: teardown stages must run in reverse init order")
        if teardown_body.count("ble_teardown_record_error(first_error, ret)") < 6:
            errors.append("ble_teardown_stack_locked: every teardown stage must preserve its error")
        if "static bool s_ble_partial_init = false;" not in device_code:
            errors.append("ble_device.c: partial-init tracking must default false")
        if "#include \"esp_bt.h\"" not in device_raw or "#include \"esp_bt_main.h\"" not in device_raw:
            errors.append("ble_device.c: teardown must include esp_bt.h and esp_bt_main.h for status queries")

        teardown_blocks = _find_if_blocks(teardown_body)

        def _guarded_clears(assignment, guard_regex, label):
            total = teardown_body.count(assignment)
            if total == 0:
                errors.append(f"ble_teardown_stack_locked: missing {assignment}")
                return
            guarded = 0
            for block in teardown_blocks:
                if re.search(guard_regex, block["cond"]) and assignment in block["then_body"]:
                    guarded += block["then_body"].count(assignment)
            if guarded != total:
                errors.append(
                    f"ble_teardown_stack_locked: {label} clear must be guarded by status confirmation"
                )

        _guarded_clears(
            "s_ble_bluedroid_inited = false;",
            r"==\s*ESP_BLUEDROID_STATUS_UNINITIALIZED\b",
            "s_ble_bluedroid_inited",
        )
        _guarded_clears(
            "s_ble_controller_inited = false;",
            r"==\s*ESP_BT_CONTROLLER_STATUS_IDLE\b",
            "s_ble_controller_inited",
        )

        bluedroid_deinit_pos = teardown_body.find("esp_bluedroid_deinit()")
        bluedroid_status_pos = teardown_body.find("esp_bluedroid_get_status()", bluedroid_deinit_pos)
        if bluedroid_deinit_pos < 0 or bluedroid_status_pos < bluedroid_deinit_pos:
            errors.append("ble_teardown_stack_locked: esp_bluedroid_deinit must be followed by status confirmation")
        else:
            has_post_clear = any(
                re.search(r"==\s*ESP_BLUEDROID_STATUS_UNINITIALIZED\b", b["cond"])
                and "s_ble_bluedroid_inited = false;" in b["then_body"]
                and b["then_start"] > bluedroid_deinit_pos
                for b in teardown_blocks
            )
            if not has_post_clear:
                errors.append("ble_teardown_stack_locked: Bluedroid clear after deinit must require UNINITIALIZED status")
        controller_deinit_pos = teardown_body.find("esp_bt_controller_deinit()")
        controller_status_pos = teardown_body.find("esp_bt_controller_get_status()", controller_deinit_pos)
        if controller_deinit_pos < 0 or controller_status_pos < controller_deinit_pos:
            errors.append("ble_teardown_stack_locked: esp_bt_controller_deinit must be followed by status confirmation")
        else:
            has_post_clear = any(
                re.search(r"==\s*ESP_BT_CONTROLLER_STATUS_IDLE\b", b["cond"])
                and "s_ble_controller_inited = false;" in b["then_body"]
                and b["then_start"] > controller_deinit_pos
                for b in teardown_blocks
            )
            if not has_post_clear:
                errors.append("ble_teardown_stack_locked: controller clear after deinit must require IDLE status")
        if "ret == ESP_OK || ret == ESP_ERR_INVALID_STATE" in teardown_body:
            errors.append("ble_teardown_stack_locked: invalid-state must not be blanket success for deinit stages")
        hid_deinit_pos = teardown_body.find("esp_hidd_dev_deinit(hid_dev)")
        if hid_deinit_pos < 0 or "if (ret == ESP_OK)" not in teardown_body[hid_deinit_pos : hid_deinit_pos + 220]:
            errors.append("ble_teardown_stack_locked: hid_dev must clear only on confirmed ESP_OK release")

        controller_region = [
            b for b in teardown_blocks
            if "!s_ble_bluedroid_inited" in b["cond"] and "esp_bt_controller_deinit()" in b["then_body"]
        ]
        if not controller_region:
            errors.append("ble_teardown_stack_locked: controller teardown must be gated on Bluedroid release")
        else:
            start_c, end_c = controller_region[0]["then_start"], controller_region[0]["then_end"]
            for call in re.finditer(r"esp_bt_controller_(?:disable|deinit)\s*\(", teardown_body):
                if not (start_c <= call.start() < end_c):
                    errors.append("ble_teardown_stack_locked: controller teardown must not run while Bluedroid flag is set")
                    break
            else_body = controller_region[0].get("else_body") or ""
            if "ESP_LOGW(TAG," not in else_body or "first_error = ESP_ERR_INVALID_STATE" not in else_body:
                errors.append(
                    "ble_teardown_stack_locked: Bluedroid-held path must skip/log controller teardown and record error"
                )

        safe_true_blocks = [
            b for b in teardown_blocks
            if "s_ble_teardown_safe = true;" in b["then_body"]
        ]
        if len(safe_true_blocks) != 1 or teardown_body.count("s_ble_teardown_safe = true;") != 1:
            errors.append("ble_teardown_stack_locked: sleep-safe true must occur only once")
        else:
            safe_block = safe_true_blocks[0]
            if not re.search(r"first_error\s*==\s*ESP_OK", safe_block["cond"]):
                errors.append("ble_teardown_stack_locked: sleep-safe true must require first_error == ESP_OK")
            if "s_ble_partial_init = false;" not in safe_block["then_body"]:
                errors.append("ble_teardown_stack_locked: clean teardown must clear partial-init tracking")
            else_body = safe_block.get("else_body") or ""
            if "s_ble_teardown_safe = false;" not in else_body or "s_ble_partial_init = true;" not in else_body:
                errors.append("ble_teardown_stack_locked: errors must retain partial metadata and unsafe state")
        if "s_ble_teardown_safe = (first_error == ESP_OK);" in teardown_body:
            errors.append("ble_teardown_stack_locked: static check expects explicit clean/error branches")

    deinit_body = _c_function_body(device_code, "deinit_ble_device")
    if deinit_body is None:
        errors.append("ble_device.c: missing deinit_ble_device")
    else:
        if "ble_teardown_stack_locked()" not in deinit_body:
            errors.append("deinit_ble_device: must use shared teardown helper")
        if "return first_error;" not in deinit_body:
            errors.append("deinit_ble_device: must return the aggregated first error")
        if "return ret;" in deinit_body:
            errors.append("deinit_ble_device: final return must not overwrite earlier errors")
        if "s_ble_teardown_safe = false;" not in deinit_body or "s_ble_partial_init = true;" not in deinit_body:
            errors.append("deinit_ble_device: lock failure must stay unsafe and partial for retry")

    init_body = _c_function_body(device_code, "init_ble_device")
    if init_body is None:
        errors.append("ble_device.c: missing init_ble_device")
    else:
        lock_match = re.search(r"if\s*\(\s*!\s*ble_hid_lock\s*\(\s*\)\s*\)", init_body)
        unsafe_match = re.search(r"s_ble_teardown_safe\s*=\s*false\s*;", init_body)
        resource_match = re.search(
            r"\b(?:init_bt_controller|esp_ble_gap_register_callback|esp_ble_gatts_register_callback|"
            r"esp_hidd_dev_init|layout_service_init|ble_events_init|ble_gap_set_sec_params|"
            r"ble_gap_recovery_init)\s*\(",
            init_body,
        )
        if lock_match is None or unsafe_match is None or resource_match is None:
            errors.append("init_ble_device: missing lock/unsafe-mark/resource-acquisition ordering")
        elif not (lock_match.end() < unsafe_match.start() < resource_match.start()):
            errors.append(
                "init_ble_device: s_ble_teardown_safe=false must occur after lock acquisition "
                "and before the first resource-acquiring init call"
            )
        if re.search(r"s_ble_teardown_safe\s*=\s*true\s*;", init_body):
            errors.append("init_ble_device: successful init must not mark sleep-safe")
        if "s_ble_partial_init = true;" not in init_body:
            errors.append("init_ble_device: must mark partial-init before resource acquisition")
        if "ble_teardown_stack_locked()" not in init_body:
            errors.append("init_ble_device: early failure paths must invoke shared cleanup helper")
        if "s_ble_partial_init = false;" not in init_body:
            errors.append("init_ble_device: successful init must clear partial-init tracking")
        if "goto fail" not in init_body:
            errors.append("init_ble_device: early failures must converge on cleanup path")

    init_ctrl_body = _c_function_body(device_code, "init_bt_controller")
    if init_ctrl_body is None:
        errors.append("ble_device.c: missing init_bt_controller")
    else:
        ctrl_init_pos = init_ctrl_body.find("esp_bt_controller_init")
        ctrl_flag_pos = init_ctrl_body.find("s_ble_controller_inited = true;")
        blue_init_pos = init_ctrl_body.find("esp_bluedroid_init_with_cfg")
        blue_flag_pos = init_ctrl_body.find("s_ble_bluedroid_inited = true;")
        if ctrl_init_pos < 0 or ctrl_flag_pos < ctrl_init_pos:
            errors.append("init_bt_controller: controller-inited flag must be set after init succeeds")
        if blue_init_pos < 0 or blue_flag_pos < blue_init_pos:
            errors.append("init_bt_controller: bluedroid-inited flag must be set after init succeeds")
    if "static volatile bool s_ble_teardown_safe = true;" not in device_code:
        errors.append("ble_device.c: boot state must default teardown-safety safe")
    if "static bool s_ble_partial_init = false;" not in device_code:
        errors.append("ble_device.c: partial-init tracking must default false")
    if "ble_is_sleep_safe()" not in idle_code:
        errors.append("idle_detection.c: light-sleep gate must use ble_is_sleep_safe()")
    if re.search(r"is_ble_ready\s*\(\s*\)\s*==\s*false|!\s*is_ble_ready\s*\(\s*\)", idle_code):
        errors.append("idle_detection.c: must not treat !is_ble_ready() alone as sleep-safe")

    legacy_flags = (
        "s_config_in_flight", "s_start_api_pending", "s_start_in_flight",
        "s_stop_restart", "s_stop_in_flight", "s_config_generation",
        "s_start_generation", "s_adv_timer", "s_adv_op_token", "s_timer_token",
    )
    for flag in legacy_flags:
        if re.search(r"\b" + flag + r"\b", gap_code):
            errors.append(f"ble_gap.c: legacy flag/timer {flag} must be removed")
    for required in ("ble_adv_sequencer_t", "ble_adv_seq_event", "ble_adv_seq_async_done",
                     "ble_adv_seq_take_deferred_op", "ble_adv_seq_sync_fail",
                     "ble_adv_seq_retry_expired", "ble_adv_seq_deferred_pending"):
        if required not in gap_code:
            errors.append(f"ble_gap.c: advertising lifecycle must route through sequencer ({required})")
    for evt in ("BLE_ADV_EVT_INIT", "BLE_ADV_EVT_DEINIT", "BLE_ADV_EVT_CONNECTED",
                "BLE_ADV_EVT_UNEXPECTED_DISCONNECT", "BLE_ADV_EVT_USER_DISABLE",
                "BLE_ADV_EVT_ADV_SPEED_CHANGED"):
        if evt not in gap_code:
            errors.append(f"ble_gap.c: missing FSM event {evt}")
    for op in ("BLE_ADV_OP_CONFIG", "BLE_ADV_OP_START", "BLE_ADV_OP_STOP"):
        if op not in gap_code:
            errors.append(f"ble_gap.c: missing sequencer op {op}")
    for timer in ("s_retry_timer", "s_action_timer", "ble_adv_retry_timer_cb", "ble_adv_action_timer_cb"):
        if timer not in gap_code:
            errors.append(f"ble_gap.c: retry and action timers must be separate ({timer})")
    retry_cb = _c_function_body(gap_code, "ble_adv_retry_timer_cb")
    if retry_cb is None or "ble_adv_seq_retry_expired" not in retry_cb:
        errors.append("ble_adv_retry_timer_cb: retry timer callback must expire through sequencer")
    action_cb = _c_function_body(gap_code, "ble_adv_action_timer_cb")
    if action_cb is None:
        errors.append("ble_gap.c: missing ble_adv_action_timer_cb")
    else:
        if "ble_adv_seq_take_deferred_op" not in action_cb:
            errors.append("ble_adv_action_timer_cb: must atomically claim one deferred operation")
        if "ble_adv_seq_sync_fail(&s_adv_seq, op, op_id" not in action_cb:
            errors.append("ble_adv_action_timer_cb: sync failure must use launch op_id/current token")
    if "BLE_ADV_ACTION_ARM_RETRY_TIMER" not in gap_code:
        errors.append("ble_gap.c: must handle ARM_RETRY_TIMER action")
    for func, evt in (("ble_gap_recovery_init", "BLE_ADV_EVT_INIT"),
                      ("ble_gap_recovery_deinit", "BLE_ADV_EVT_DEINIT"),
                      ("ble_gap_notify_connected", "BLE_ADV_EVT_CONNECTED"),
                      ("ble_gap_adv_to_any", "BLE_ADV_EVT_ADV_SPEED_CHANGED")):
        body = _c_function_body(gap_code, func)
        if body is None or evt not in body:
            errors.append(f"ble_gap.c: {func} must dispatch {evt}")
    init_body = _c_function_body(gap_code, "ble_gap_recovery_init")
    if init_body is None or "ble_adv_seq_init(&s_adv_seq, s_adv_generation_seed)" not in init_body:
        errors.append("ble_gap_recovery_init: must seed sequencer from persistent generation seed")
    elif "ble_adv_retry_timer_cb" not in init_body or "ble_adv_action_timer_cb" not in init_body:
        errors.append("ble_gap_recovery_init: must create separate retry and action timers")
    gap_deinit_body = _c_function_body(gap_code, "ble_gap_recovery_deinit")
    if gap_deinit_body is None or "ble_adv_delete_timer(retry_timer" not in gap_deinit_body or \
            "ble_adv_delete_timer(action_timer" not in gap_deinit_body:
        errors.append("ble_gap_recovery_deinit: must delete both retry and action timers")
    if "s_adv_generation_seed = s_adv_seq.fsm.generation" not in gap_code:
        errors.append("ble_gap.c: must preserve last generation seed across init/deinit")
    if re.search(r"s_adv_generation_seed\s*=\s*[01]u?\s*;", gap_code):
        errors.append("ble_gap.c: generation seed must not reset to 0/1 on wake/reinit")
    reqbody = _c_function_body(gap_code, "ble_gap_request_adv_recovery")
    if reqbody is None or "BLE_ADV_EVT_UNEXPECTED_DISCONNECT" not in reqbody or "BLE_ADV_EVT_USER_DISABLE" not in reqbody:
        errors.append("ble_gap.c: disconnect recovery must dispatch UNEXPECTED_DISCONNECT/USER_DISABLE")

    # Power/disconnect/recovery paths must never change the Report Target.
    for path in (policy_h, policy_c, seq_h, seq_c, gap_path, pwr_path, idle_path, device_path):
        code = strip_c(path.read_text(encoding="utf-8"))
        if re.search(r"\b(?:update_report_target|update_ble_report_target_conn)\b", code):
            errors.append(f"{path.name}: power/disconnect/recovery path must not change Report Target")
        if re.search(r"\bfunction_state\.report_target\b|\breport_target\.target\b|\bTARGET_(?:USB|BLE|BROADCAST)\b", code):
            errors.append(f"{path.name}: power/disconnect/recovery path must not auto-switch Report Target")

    makefile_path = root / "tests" / "Makefile"
    makefile_text = makefile_path.read_text(encoding="utf-8") if makefile_path.is_file() else ""
    for target in ("test_ble_adv_fsm", "test_ble_adv_sequencer"):
        if target not in makefile_text:
            errors.append(f"tests/Makefile: missing {target} target")
        if f"./{target}" not in makefile_text:
            errors.append(f"tests/Makefile: {target} must run in test target")


def check_menu_enter_feedback_invariants(root, errors):
    display_dir = root / "components" / "display"
    helper_path = display_dir / "menu_enter_feedback.c"
    header_path = display_dir / "private_include" / "menu_enter_feedback.h"
    menu_path = display_dir / "menu_state_machine.c"
    pw_path = display_dir / "keyboard_gui_passwords.c"
    cmake_path = display_dir / "CMakeLists.txt"
    makefile_path = root / "tests" / "Makefile"
    for label, path in (
        ("menu_enter_feedback.c", helper_path),
        ("menu_enter_feedback.h", header_path),
        ("menu_state_machine.c", menu_path),
        ("keyboard_gui_passwords.c", pw_path),
        ("display/CMakeLists.txt", cmake_path),
        ("tests/Makefile", makefile_path),
    ):
        if not path.is_file():
            errors.append(f"missing menu Enter feedback file {label}")
            return

    helper_raw = helper_path.read_text(encoding="utf-8")
    helper = strip_c(helper_raw)
    header = strip_c(header_path.read_text(encoding="utf-8"))
    menu = strip_c(menu_path.read_text(encoding="utf-8"))
    pw = strip_c(pw_path.read_text(encoding="utf-8"))
    cmake = cmake_path.read_text(encoding="utf-8")
    makefile = makefile_path.read_text(encoding="utf-8")

    if "menu_enter_feedback.c" not in cmake:
        errors.append("display/CMakeLists.txt: shared menu_enter_feedback.c source missing")
    if "test_menu_enter_feedback" not in makefile or \
            "./test_menu_enter_feedback" not in makefile:
        errors.append("tests/Makefile: menu Enter feedback host test missing from test target")
    if makefile.count("menu_enter_feedback.c") < 3:
        errors.append("tests/Makefile: menu feedback helper must be linked into menu tests")

    def header_value(name):
        match = re.search(r"#define\s+" + re.escape(name) + r"\s+(0x[0-9A-Fa-f]+|\d+)u?\b",
                          header)
        return int(match.group(1), 0) if match else None

    border_width = header_value("MENU_ENTER_FEEDBACK_BORDER_WIDTH_PX")
    color_hex = header_value("MENU_ENTER_FEEDBACK_COLOR_HEX")
    hold_ms = header_value("MENU_ENTER_FEEDBACK_HOLD_MS")
    fade_ms = header_value("MENU_ENTER_FEEDBACK_FADE_MS")
    if border_width != 2:
        errors.append("menu_enter_feedback.h: border width must be 2 px")
    if color_hex != 0x00AAFF:
        errors.append("menu_enter_feedback.h: accent border color must be 0x00AAFF")
    if hold_ms is None or fade_ms is None or not (120 <= hold_ms + fade_ms <= 180):
        errors.append("menu_enter_feedback.h: pulse+fade duration must be 120-180 ms")

    if not re.search(r"\blv_layer_top\s*\(\s*\)", helper):
        errors.append("menu_enter_feedback.c: overlay must use lv_layer_top()")
    if re.search(r"\b(?:malloc|calloc|realloc|free|heap_caps_malloc|"
                 r"heap_caps_calloc|heap_caps_free)\s*\(", helper):
        errors.append("menu_enter_feedback.c: helper must not allocate per press")
    if not re.search(r"\bstatic\s+lv_obj_t\s*\*\s*s_overlay\b", helper):
        errors.append("menu_enter_feedback.c: overlay object must be static and reused")
    if not re.search(r"\bstatic\s+lv_timer_t\s*\*\s*s_timer\b", helper):
        errors.append("menu_enter_feedback.c: timer must be static and reused")
    if len(re.findall(r"\blv_obj_create\s*\(", helper)) != 1:
        errors.append("menu_enter_feedback.c: overlay object must be lazy-created once")
    if len(re.findall(r"\blv_timer_create\s*\(", helper)) != 1:
        errors.append("menu_enter_feedback.c: timer must be lazy-created once")
    if not re.search(r"\blv_obj_set_size\s*\(\s*overlay\s*,\s*LCD_WIDTH\s*,\s*"
                     r"LCD_HEIGHT\s*\)", helper):
        errors.append("menu_enter_feedback.c: overlay must cover the full 284x76 screen")
    if not re.search(r"\blv_obj_set_pos\s*\(\s*overlay\s*,\s*0\s*,\s*0\s*\)", helper):
        errors.append("menu_enter_feedback.c: overlay must be positioned at 0,0")
    if not re.search(r"\blv_obj_set_style_bg_opa\s*\(\s*overlay\s*,\s*"
                     r"LV_OPA_TRANSP", helper):
        errors.append("menu_enter_feedback.c: overlay fill must be transparent")
    if not re.search(r"\blv_obj_set_style_border_width\s*\(\s*overlay\s*,\s*"
                     r"MENU_ENTER_FEEDBACK_BORDER_WIDTH_PX", helper):
        errors.append("menu_enter_feedback.c: overlay must set the shared border width")
    if not re.search(r"\blv_obj_set_style_border_color\s*\(\s*overlay\s*,\s*"
                     r"lv_color_hex\s*\(\s*MENU_ENTER_FEEDBACK_COLOR_HEX\s*\)", helper):
        errors.append("menu_enter_feedback.c: overlay must set the shared border color")
    for flag in ("LV_OBJ_FLAG_SCROLLABLE", "LV_OBJ_FLAG_CLICKABLE"):
        if not re.search(r"\blv_obj_(?:remove|clear)_flag\s*\(\s*overlay\s*,\s*"
                         + flag, helper):
            errors.append(
                f"menu_enter_feedback.c: overlay must clear {flag} for input pass-through")
    if not re.search(r"\blv_obj_add_flag\s*\(\s*overlay\s*,\s*LV_OBJ_FLAG_HIDDEN",
                     helper):
        errors.append("menu_enter_feedback.c: overlay must start hidden")
    if "lv_refr_now" in helper:
        errors.append(
            "menu_enter_feedback.c: feedback must not force a blocking lv_refr_now flush")
    ensure_body = _c_function_body(helper, "menu_enter_feedback_ensure_objects")
    if ensure_body is None:
        errors.append("menu_enter_feedback.c: missing lazy object ensure function")
    else:
        ensure_conditions = [_norm_c_condition(c)
                             for c in _c_if_conditions(ensure_body)]
        overlay_guard = any(c in ("!s_overlay", "s_overlay==NULL", "NULL==s_overlay")
                            for c in ensure_conditions)
        timer_guard = any(c in ("!s_timer", "s_timer==NULL", "NULL==s_timer")
                          for c in ensure_conditions)
        always_true = any(c in ("1", "true", "!0", "0==0")
                          for c in ensure_conditions)
        if not overlay_guard or not timer_guard or always_true:
            errors.append(
                "menu_enter_feedback.c: lazy overlay/timer guards must test the "
                "s_overlay/s_timer pointers, not constants")

    trigger_body = _c_function_body(helper, "menu_enter_feedback_trigger")
    cancel_body = _c_function_body(helper, "menu_enter_feedback_cancel")
    reset_body = _c_function_body(helper, "menu_enter_feedback_reset")
    timer_body = _c_function_body(helper, "menu_enter_feedback_timer_cb")
    if trigger_body is None or cancel_body is None or reset_body is None or timer_body is None:
        errors.append("menu_enter_feedback.c: missing trigger/cancel/reset/timer functions")
    else:
        if "LV_OBJ_FLAG_HIDDEN" not in trigger_body or \
                "LV_OPA_COVER" not in trigger_body or \
                "lv_timer_reset" not in trigger_body or \
                "lv_timer_resume" not in trigger_body:
            errors.append(
                "menu_enter_feedback.c: trigger must show full-bright pulse and restart timer")
        if "lv_timer_pause" not in cancel_body or "LV_OBJ_FLAG_HIDDEN" not in cancel_body:
            errors.append("menu_enter_feedback.c: cancel must pause timer and hide overlay")
        if "lv_timer_delete" not in reset_body or "lv_obj_delete" not in reset_body:
            errors.append("menu_enter_feedback.c: reset must delete static timer/overlay")
        if "lv_tick_get" not in timer_body or "MENU_ENTER_FEEDBACK_DURATION_MS" not in timer_body \
                or "menu_enter_feedback_cancel" not in timer_body:
            errors.append("menu_enter_feedback.c: timer must fade to cancel at configured duration")
        if "lv_obj_invalidate" not in trigger_body:
            errors.append(
                "menu_enter_feedback.c: trigger must invalidate the overlay for the next refresh")

    # Common menu Enter path only: trigger only on handled Enter, after the
    # action/navigation, and never from other events or per-screen code.
    if menu.count("menu_enter_feedback_trigger") != 2:
        errors.append(
            "menu_state_machine.c: Enter feedback trigger must appear exactly twice "
            "(navigation + accepted action) in the common path")
    event_body = _c_function_body(menu, "menu_state_process_event")
    if event_body is None:
        errors.append("menu_state_machine.c: missing menu_state_process_event")
    else:
        enter_pos = event_body.find("case INPUT_EVENT_ENTER:")
        esc_pos = event_body.find("case INPUT_EVENT_ESC:")
        if enter_pos < 0 or esc_pos < 0 or esc_pos <= enter_pos:
            errors.append("menu_state_machine.c: missing ENTER/ESC cases")
        else:
            enter_case = event_body[enter_pos:esc_pos]
            if enter_case.count("menu_enter_feedback_trigger") != 2:
                errors.append(
                    "menu_state_machine.c: feedback trigger must live only in ENTER case")
            if not re.search(
                    r"if\s*\([^)]*action_ret\s*==\s*ESP_OK[^)]*\)\s*\{"
                    r"[^}]*menu_enter_feedback_trigger\s*\(\s*\)\s*;",
                    enter_case, re.S):
                errors.append(
                    "menu_state_machine.c: action feedback must be gated on ESP_OK accepted result")
            if not re.search(
                    r"if\s*\([^)]*menu_active[^)]*\)\s*\{"
                    r"[^}]*menu_enter_feedback_trigger\s*\(\s*\)\s*;",
                    enter_case, re.S):
                errors.append(
                    "menu_state_machine.c: navigation feedback must be gated on active menu screen")
            action_call = enter_case.find("user_action(")
            nav_call = enter_case.find("menu_navigate_to(target)")
            trigger_positions = [m.start() for m in
                                 re.finditer(r"menu_enter_feedback_trigger\s*\(", enter_case)]
            if action_call < 0 or nav_call < 0 or len(trigger_positions) != 2 or \
                    trigger_positions[0] < nav_call or trigger_positions[1] < action_call:
                errors.append(
                    "menu_state_machine.c: feedback trigger must run after action/navigation")

    nav_body = _c_function_body(menu, "menu_navigate_to")
    if nav_body is None or "menu_enter_feedback_cancel" not in nav_body:
        errors.append("menu_state_machine.c: menu_navigate_to must cancel feedback")
    elif nav_body.find("menu_enter_feedback_cancel") > nav_body.find("prepare_gui_func(target)"):
        errors.append("menu_state_machine.c: navigation cancel must precede target prepare")
    return_body = _c_function_body(menu, "menu_return_to_keyboard_mode")
    if return_body is None or "menu_enter_feedback_cancel" not in return_body:
        errors.append("menu_state_machine.c: menu_return_to_keyboard_mode must cancel feedback")
    init_body = _c_function_body(menu, "menu_state_init")
    if init_body is None or "menu_enter_feedback_reset" not in init_body:
        errors.append("menu_state_machine.c: menu_state_init must reset feedback state")

    for display_path in sorted(display_dir.glob("*.c")):
        if display_path.name in ("menu_state_machine.c", "menu_enter_feedback.c"):
            continue
        code = strip_c(display_path.read_text(encoding="utf-8"))
        if "menu_enter_feedback_trigger" in code:
            errors.append(
                f"{display_path.name}: feedback trigger must stay in common menu Enter path")

    pw_action = _c_function_body(pw, "keyboard_gui_passwords_action")
    if pw_action is None:
        errors.append("keyboard_gui_passwords.c: missing keyboard_gui_passwords_action")
    else:
        if not re.search(r"\bbool\s+handled\s*=", pw_action):
            errors.append("keyboard_gui_passwords.c: password action must track handled state")
        if not re.search(r"return\s+handled\s*\?\s*ESP_OK\s*:\s*ESP_ERR_INVALID_STATE",
                         pw_action):
            errors.append(
                "keyboard_gui_passwords.c: rejected/no-op password Enter must return non-OK")
        for mode in ("add", "input", "picker", "delete"):
            if not re.search(r"handled\s*=\s*password_gui_action_" + mode +
                             r"\s*\(\s*gui\s*\)", pw_action):
                errors.append(
                    f"keyboard_gui_passwords.c: {mode} action must report handled result")
    for func in ("add", "input", "picker", "delete", "form"):
        if not re.search(r"static\s+bool\s+password_gui_action_" + func +
                         r"\s*\(\s*password_gui_t\s*\*gui\s*\)", pw):
            errors.append(
                f"keyboard_gui_passwords.c: password_gui_action_{func} must return handled bool")
    input_body = _c_function_body(pw, "password_gui_action_input")
    picker_body = _c_function_body(pw, "password_gui_action_picker")
    if input_body is None or picker_body is None:
        errors.append("keyboard_gui_passwords.c: missing input/picker action handlers")
    else:
        for label, body, state in (("input", input_body, "INPUT_STATE_TYPING"),
                                   ("picker", picker_body, "PICKER_STATE_TYPING")):
            if not re.search(r"case\s+" + state + r"\s*:.*?return\s+false\s*;",
                             body, re.S):
                errors.append(
                    f"keyboard_gui_passwords.c: {label} typing state must suppress Enter")
            if "password_gui_handle_unselected_list" not in body:
                errors.append(
                    f"keyboard_gui_passwords.c: {label} empty-list Enter must be rejected")
    if not re.search(r"static\s+bool\s+password_gui_perform_delete\s*\(", pw):
        errors.append("keyboard_gui_passwords.c: delete result must distinguish failure")
    for load_func in ("password_gui_load_select", "password_gui_load_picker"):
        if not re.search(r"static\s+bool\s+" + load_func +
                         r"\s*\(\s*password_gui_t\s*\*gui\s*\)", pw):
            errors.append(
                f"keyboard_gui_passwords.c: {load_func} must report reload success")
    if input_body is not None and not re.search(
            r"case\s+INPUT_STATE_(?:FAILED|DONE)\s*:\s*"
            r"(?:case\s+INPUT_STATE_(?:FAILED|DONE)\s*:\s*)?"
            r"password_gui_reset_flow\s*\(\s*gui\s*\)\s*;\s*"
            r"return\s+password_gui_load_select\s*\(\s*gui\s*\)\s*;",
            input_body, re.S):
        errors.append(
            "keyboard_gui_passwords.c: Input DONE/FAILED must return reload result")
    if picker_body is not None and not re.search(
            r"case\s+PICKER_STATE_(?:FAILED|DONE)\s*:\s*"
            r"(?:case\s+PICKER_STATE_(?:FAILED|DONE)\s*:\s*)?"
            r"password_gui_reset_flow\s*\(\s*gui\s*\)\s*;\s*"
            r"return\s+password_gui_load_picker\s*\(\s*gui\s*\)\s*;",
            picker_body, re.S):
        errors.append(
            "keyboard_gui_passwords.c: Picker DONE/FAILED must return reload result")
    if not re.search(r"\bbool\s+reload_ok\s*=\s*password_gui_load_select\s*\(\s*gui\s*\)"
                     r".*?return\s+reload_ok\s*;", pw, re.S):
        errors.append(
            "keyboard_gui_passwords.c: delete success must propagate reload result")
    if not re.search(r"static\s+bool\s+password_gui_delete_cancel\s*\(", pw):
        errors.append(
            "keyboard_gui_passwords.c: delete cancel must report reload success")
    delete_cancel_body = _c_function_body(pw, "password_gui_delete_cancel")
    if delete_cancel_body is None:
        errors.append("keyboard_gui_passwords.c: missing password_gui_delete_cancel")
    else:
        final_return = re.search(r"\breturn\b([^;]*);\s*$",
                                 delete_cancel_body.strip(), re.S)
        final_expr = (_strip_outer_parens(re.sub(r"\s+", "", final_return.group(1)))
                      if final_return else None)
        if final_expr != "password_gui_load_select(gui)" or \
                delete_cancel_body.count("password_gui_load_select") != 1:
            errors.append(
                "keyboard_gui_passwords.c: delete cancel must return the "
                "password_gui_load_select result, not discard it")
    delete_action_body = _c_function_body(pw, "password_gui_action_delete")
    if delete_action_body is None:
        errors.append("keyboard_gui_passwords.c: missing password_gui_action_delete")
    elif not re.search(
            r"case\s+DELETE_STATE_CONFIRM\s*:.*?"
            r"if\s*\(\s*password_manager_is_unlocked\s*\(\s*\)\s*\)\s*\{\s*"
            r"return\s+password_gui_perform_delete\s*\(\s*gui\s*\)\s*;\s*\}",
            delete_action_body, re.S):
        errors.append(
            "keyboard_gui_passwords.c: DELETE_STATE_CONFIRM Enter must return "
            "the delete result")
    escape_handler_body = _c_function_body(pw, "keyboard_gui_passwords_handle_escape")
    input_handler_body = _c_function_body(pw, "keyboard_gui_passwords_handle_input")
    if (escape_handler_body is None or input_handler_body is None or
            "password_gui_delete_cancel" not in escape_handler_body or
            "password_gui_delete_cancel" not in input_handler_body):
        errors.append(
            "keyboard_gui_passwords.c: delete confirm cancel paths (Esc/Backspace) "
            "must invoke password_gui_delete_cancel and preserve its reload result")

    sched_path = display_dir / "gui_refresh_scheduler.c"
    sched_h_path = display_dir / "private_include" / "gui_refresh_scheduler.h"
    gui_path = display_dir / "keyboard_gui.c"
    for label, path in (
        ("gui_refresh_scheduler.c", sched_path),
        ("gui_refresh_scheduler.h", sched_h_path),
        ("keyboard_gui.c", gui_path),
    ):
        if not path.is_file():
            errors.append(f"missing menu Enter feedback cadence file {label}")
            return
    sched = strip_c(sched_path.read_text(encoding="utf-8"))
    sched_h = strip_c(sched_h_path.read_text(encoding="utf-8"))
    gui = strip_c(gui_path.read_text(encoding="utf-8"))
    if "gui_refresh_scheduler.c" not in cmake:
        errors.append("display/CMakeLists.txt: gui_refresh_scheduler.c source missing")
    if "gui_refresh_scheduler.c" not in makefile:
        errors.append("tests/Makefile: cadence scheduler must be linked into host feedback tests")
    fast_match = re.search(
        r"#define\s+GUI_REFRESH_FAST_PERIOD_MS\s+(\d+)u?\b", sched_h)
    if fast_match is None or not (20 <= int(fast_match.group(1)) <= 30):
        errors.append("gui_refresh_scheduler.h: transient cadence must be ~20-30 ms")

    effective_body = _c_function_body(sched, "gui_refresh_scheduler_effective")
    apply_body = _c_function_body(sched, "gui_refresh_scheduler_apply")
    transition_body = _c_function_body(sched, "gui_refresh_scheduler_transition")
    set_base_body = _c_function_body(sched, "gui_refresh_scheduler_set_base")
    begin_body = _c_function_body(sched, "gui_refresh_scheduler_begin_fast")
    end_body = _c_function_body(sched, "gui_refresh_scheduler_end_fast")
    if any(body is None for body in (effective_body, apply_body, transition_body,
                                     set_base_body, begin_body, end_body)):
        errors.append("gui_refresh_scheduler.c: missing scheduler state functions")
    else:
        if "base_period_ms == 0" not in effective_body or \
                "fast_period_ms < scheduler->base_period_ms" not in effective_body:
            errors.append(
                "gui_refresh_scheduler.c: effective period must layer fast cadence "
                "over a nonzero base and stop at base 0"
            )
        if not re.search(r"if\s*\(\s*err\s*==\s*ESP_OK\s*\)\s*\{"
                         r"[^}]*applied_period_ms\s*=\s*period_ms", apply_body, re.S):
            errors.append(
                "gui_refresh_scheduler.c: applied_period_ms may only update after apply succeeds")
        for marker in ("old_base = scheduler->base_period_ms",
                       "old_fast = scheduler->fast_active",
                       "old_applied = scheduler->applied_period_ms",
                       "gui_refresh_scheduler_apply(scheduler, new_period)",
                       "gui_refresh_scheduler_apply(scheduler, old_applied)"):
            if marker not in transition_body:
                errors.append(
                    "gui_refresh_scheduler.c: transition must save old state and roll back "
                    "hardware to the old applied period")
                break
        if not re.search(r"if\s*\(\s*rollback_err\s*!=\s*ESP_OK\s*\)\s*\{"
                         r"[^}]*applied_period_ms\s*=\s*0[^}]*fast_active\s*=\s*false",
                         transition_body, re.S):
            errors.append(
                "gui_refresh_scheduler.c: failed rollback must not claim an applied period "
                "or active fast state")
        if "base_period_ms == 0" not in set_base_body or \
                "gui_refresh_scheduler_transition" not in set_base_body:
            errors.append(
                "gui_refresh_scheduler.c: base rate 0 must clear fast state through rollback transition"
            )
        if "base_period_ms == 0" not in begin_body or \
                "ESP_ERR_INVALID_STATE" not in begin_body or \
                "gui_refresh_scheduler_transition" not in begin_body:
            errors.append(
                "gui_refresh_scheduler.c: begin_fast must refuse to wake a suspended (0) base rate"
            )
        if "fast_active" not in end_body or \
                "gui_refresh_scheduler_transition" not in end_body:
            errors.append(
                "gui_refresh_scheduler.c: end_fast must clear fast state and restore base cadence"
            )

    if "menu_state_update_rate_changed" in sched:
        errors.append(
            "gui_refresh_scheduler.c: transient cadence must not change menu timeout rate state"
        )
    begin_gui_body = _c_function_body(gui, "keyboard_gui_begin_transient_refresh")
    end_gui_body = _c_function_body(gui, "keyboard_gui_end_transient_refresh")
    if begin_gui_body is None or "gui_refresh_scheduler_begin_fast" not in begin_gui_body:
        errors.append("keyboard_gui.c: missing begin transient refresh hook")
    if end_gui_body is None or "gui_refresh_scheduler_end_fast" not in end_gui_body:
        errors.append("keyboard_gui.c: missing end transient refresh hook")
    elif "ESP_LOGE" not in end_gui_body or \
            not re.search(r"if\s*\(\s*ret\s*!=\s*ESP_OK\s*\)", end_gui_body):
        errors.append(
            "keyboard_gui.c: end transient refresh must log restore failures, not discard them")
    for func in ("keyboard_gui_begin_transient_refresh",
                 "keyboard_gui_end_transient_refresh",
                 "update_lvgl_timer_apply"):
        body = _c_function_body(gui, func)
        if body and "menu_state_update_rate_changed" in body:
            errors.append(
                f"keyboard_gui.c: {func} must not alter menu timeout rate state"
            )
        if body and "s_current_update_period_ms" in body:
            errors.append(
                f"keyboard_gui.c: {func} must not mutate the logical update period"
            )

    trigger_conditions = [_norm_c_call_guard(c)
                          for c in _c_if_conditions(trigger_body)]
    cadence_guard = any(
        c in ("keyboard_gui_begin_transient_refresh()!=ESP_OK",
              "ESP_OK!=keyboard_gui_begin_transient_refresh()")
        for c in trigger_conditions)
    if trigger_body.count("keyboard_gui_begin_transient_refresh") != 1 or \
            not cadence_guard:
        errors.append(
            "menu_enter_feedback.c: trigger must guard transient fast cadence with "
            "exactly the function comparison, without logical wrapping")
    if "keyboard_gui_end_transient_refresh" not in cancel_body:
        errors.append(
            "menu_enter_feedback.c: cancel must restore base GUI cadence")
    if "menu_enter_feedback_cancel" not in reset_body:
        errors.append(
            "menu_enter_feedback.c: reset must cancel and restore base GUI cadence")

    bt_path = display_dir / "keyboard_gui_bluetooth.c"
    snake_path = display_dir / "keyboard_gui_snake.c"
    if bt_path.is_file():
        bt_body = _c_function_body(strip_c(bt_path.read_text(encoding="utf-8")),
                                   "keyboard_gui_bt_pair_kb_action")
        if bt_body is None or not re.search(
                r"return\s+ESP_ERR_INVALID_STATE\s*;\s*$", bt_body.strip()):
            errors.append(
                "keyboard_gui_bluetooth.c: passkey Enter without prompt/input must "
                "return rejected no-op")
    else:
        errors.append("missing display source keyboard_gui_bluetooth.c")
    if snake_path.is_file():
        snake_body = _c_function_body(strip_c(snake_path.read_text(encoding="utf-8")),
                                      "keyboard_gui_snake_action")
        if snake_body is None or not re.search(
                r"if\s*\(\s*g->state\s*!=\s*SNAKE_STATE_INIT\s*&&\s*"
                r"g->state\s*!=\s*SNAKE_STATE_GAME_OVER\s*\)\s*\{"
                r"[^}]*return\s+ESP_ERR_INVALID_STATE\s*;", snake_body, re.S) or \
                not re.search(r"return\s+ESP_OK\s*;\s*$", snake_body.strip()):
            errors.append(
                "keyboard_gui_snake.c: Enter while already playing must return rejected no-op")
    else:
        errors.append("missing display source keyboard_gui_snake.c")


def check_menu_timeout_invariants(root, errors):
    menu_path = root / "components" / "display" / "menu_state_machine.c"
    gui_path = root / "components" / "display" / "keyboard_gui.c"
    pw_path = root / "components" / "display" / "keyboard_gui_passwords.c"
    picker_path = root / "components" / "display" / "keyboard_gui_password_picker.c"
    for label, path in (
        ("menu_state_machine.c", menu_path),
        ("keyboard_gui.c", gui_path),
        ("keyboard_gui_passwords.c", pw_path),
        ("keyboard_gui_password_picker.c", picker_path),
    ):
        if not path.is_file():
            errors.append(f"missing display source {path.name}")
            return

    menu_code = strip_c(menu_path.read_text(encoding="utf-8"))
    gui_code = strip_c(gui_path.read_text(encoding="utf-8"))
    pw_code = strip_c(pw_path.read_text(encoding="utf-8"))
    picker_code = strip_c(picker_path.read_text(encoding="utf-8"))

    if not re.search(r"\btimeout_ms\s*=\s*5000\b", menu_code):
        errors.append("menu_state_machine.c: menu timeout must remain 5000 ms")

    event_body = _c_function_body(menu_code, "menu_state_process_event")
    if event_body is None:
        errors.append("menu_state_machine.c: missing menu_state_process_event")
    else:
        reset_re = re.compile(
            r"last_activity_time\s*=\s*esp_timer_get_time\s*\(\s*\)\s*/\s*1000"
        )
        resets = list(reset_re.finditer(event_body))
        if len(resets) != 1:
            errors.append(
                "menu_state_machine.c: menu_state_process_event must centrally "
                "reset last_activity_time once at event start"
            )
        else:
            reset_pos = resets[0].start()
            first_branch = min(
                (pos for pos in (
                    event_body.find("if ("),
                    event_body.find("switch ("),
                    event_body.find("return "),
                ) if pos >= 0),
                default=len(event_body),
            )
            if reset_pos > first_branch:
                errors.append(
                    "menu_state_machine.c: central event activity reset must be "
                    "at the start of menu_state_process_event"
                )
        completion_pos = event_body.rfind("menu_state_touch_activity")
        switch_pos = event_body.find("switch")
        if completion_pos < 0 or switch_pos < 0 or completion_pos < switch_pos:
            errors.append(
                "menu_state_machine.c: menu_state_process_event must refresh "
                "activity after the event handler/action completes"
            )

    nav_body = _c_function_body(menu_code, "menu_navigate_to")
    if nav_body is None:
        errors.append("menu_state_machine.c: missing menu_navigate_to")
    else:
        post_pos = nav_body.find("post_gui_func")
        target_pos = nav_body.find("s_menu_context.current_menu = target")
        hook_pos = nav_body.find("keyboard_gui_passwords_on_menu_navigate")
        prepare_pos = nav_body.find("prepare_gui_func(target)")
        active_pos = nav_body.find("s_menu_context.menu_active =")
        touch_pos = nav_body.rfind("menu_state_touch_activity")
        positions = [post_pos, target_pos, hook_pos, prepare_pos, active_pos, touch_pos]
        if min(positions) < 0 or positions != sorted(positions):
            errors.append(
                "menu_state_machine.c: menu_navigate_to must notify the password visit "
                "hook after post/target and refresh activity after prepare/menu_active"
            )
    if event_body is None or "keyboard_gui_passwords_handle_escape" not in event_body:
        errors.append(
            "menu_state_machine.c: Escape must let password inner prompts cancel first"
        )

    for func_name in ("menu_focus_next_child", "menu_focus_prev_child"):
        focus_body = _c_function_body(menu_code, func_name)
        if focus_body is None:
            errors.append(f"menu_state_machine.c: missing {func_name}")
            continue
        prepare_pos = focus_body.find("prepare_gui_func")
        touch_pos = focus_body.rfind("menu_state_touch_activity")
        if prepare_pos < 0 or touch_pos < prepare_pos:
            errors.append(
                f"menu_state_machine.c: {func_name} must refresh activity after prepare/render"
            )

    suspend_body = _c_function_body(menu_code, "menu_state_suspend_timeout")
    resume_body = _c_function_body(menu_code, "menu_state_resume_timeout")
    timeout_body = _c_function_body(menu_code, "menu_state_update_timeout")
    if suspend_body is None or not re.search(r"timeout_suspended\s*=\s*true", suspend_body):
        errors.append("menu_state_machine.c: menu_state_suspend_timeout must pause timeout")
    if resume_body is None or not re.search(r"timeout_suspended\s*=\s*false", resume_body) or \
            "menu_state_touch_activity" not in resume_body:
        errors.append(
            "menu_state_machine.c: menu_state_resume_timeout must clear pause and refresh activity"
        )
    if timeout_body is None or "timeout_suspended" not in timeout_body:
        errors.append("menu_state_machine.c: menu_state_update_timeout must honor suspension")

    rate_change_body = _c_function_body(menu_code, "menu_state_update_rate_changed")
    if rate_change_body is None:
        errors.append("menu_state_machine.c: missing menu_state_update_rate_changed")
    else:
        def compact(text):
            return re.sub(r"\s+", "", text)

        if "menu_state_touch_activity" in rate_change_body:
            errors.append(
                "menu_state_machine.c: unchanged update-rate transitions must not touch activity"
            )
        blocks = _find_if_blocks(rate_change_body)
        zero_to_zero = [
            block for block in blocks
            if compact(block["cond"]) == "old_period_ms==0&&new_period_ms==0"
        ]
        suspend_blocks = [
            block for block in blocks
            if compact(block["cond"]) == "new_period_ms==0"
            and _call_matches(block["then_body"], "menu_state_suspend_timeout")
        ]
        resume_blocks = [
            block for block in blocks
            if compact(block["cond"]) == "old_period_ms==0"
            and _call_matches(block["then_body"], "menu_state_resume_timeout")
        ]
        if len(zero_to_zero) != 1 or "return" not in zero_to_zero[0]["then_body"]:
            errors.append(
                "menu_state_machine.c: update-rate 0->0 transition must return without changes"
            )
        if len(suspend_blocks) != 1 or \
                len(_call_matches(rate_change_body, "menu_state_suspend_timeout")) != 1:
            errors.append(
                "menu_state_machine.c: update-rate nonzero->0 transition must suspend timeout"
            )
        if len(resume_blocks) != 1 or \
                len(_call_matches(rate_change_body, "menu_state_resume_timeout")) != 1:
            errors.append(
                "menu_state_machine.c: update-rate 0->nonzero transition must resume timeout"
            )

    render_body = _c_function_body(pw_code, "password_gui_render")
    if render_body is None:
        errors.append("keyboard_gui_passwords.c: missing password_gui_render")
    else:
        title_pos = render_body.find("lv_label_set_text(gui->title_label")
        status_pos = render_body.find("lv_label_set_text(gui->status_label")
        touch_pos = render_body.rfind("menu_state_touch_activity")
        if (min(title_pos, status_pos) < 0 or touch_pos < title_pos or
                touch_pos < status_pos):
            errors.append(
                "keyboard_gui_passwords.c: password_gui_render must refresh activity "
                "after updating LVGL header title/status labels"
            )
        if "footer_label" in render_body:
            errors.append("keyboard_gui_passwords.c: footer hint must stay removed from render")
    gui_raw_pw = pw_path.read_text(encoding="utf-8")
    if "PW_BODY_BUF_SIZE" in gui_raw_pw:
        errors.append("keyboard_gui_passwords.c: text-blob body renderer must stay removed")
    for forbidden_api in ("lv_obj_set_hidden", "lv_obj_set_scrollable"):
        for display_path in sorted(
                (root / "components" / "display").glob("*.c")):
            display_code = strip_c(display_path.read_text(encoding="utf-8"))
            if re.search(r"\b" + forbidden_api + r"\s*\(", display_code):
                errors.append(
                    f"{display_path.name}: use LVGL 9 object flags or scroll dir, "
                    f"not {forbidden_api}"
                )
    if "LV_LABEL_LONG_CLIP" in pw_code:
        errors.append("keyboard_gui_passwords.c: use LV_LABEL_LONG_MODE_CLIP for LVGL 9.x")

    def scroll_locked(body):
        return bool(
            re.search(
                r"\blv_obj_(?:remove|clear)_flag\s*\(\s*[^,]+,\s*"
                r"LV_OBJ_FLAG_SCROLLABLE\s*\)",
                body,
            )
            or re.search(
                r"\blv_obj_set_scroll_dir\s*\(\s*[^,]+,\s*LV_DIR_NONE\s*\)",
                body,
            )
        )

    set_hidden_body = _c_function_body(pw_code, "password_gui_set_hidden")
    if set_hidden_body is None:
        errors.append("keyboard_gui_passwords.c: missing password_gui_set_hidden")
    else:
        add_hidden = re.search(
            r"\blv_obj_add_flag\s*\(\s*[^,]+,\s*LV_OBJ_FLAG_HIDDEN\s*\)",
            set_hidden_body,
        )
        remove_hidden = re.search(
            r"\blv_obj_(?:remove|clear)_flag\s*\(\s*[^,]+,\s*"
            r"LV_OBJ_FLAG_HIDDEN\s*\)",
            set_hidden_body,
        )
        if add_hidden is None or remove_hidden is None:
            errors.append(
                "keyboard_gui_passwords.c: password_gui_set_hidden must use "
                "lv_obj_add_flag and lv_obj_remove_flag/lv_obj_clear_flag "
                "with LV_OBJ_FLAG_HIDDEN"
            )
    make_box_body = _c_function_body(pw_code, "password_gui_make_box")
    if make_box_body is None or not scroll_locked(make_box_body):
        errors.append(
            "keyboard_gui_passwords.c: password_gui_make_box must disable "
            "scrolling with LV_OBJ_FLAG_SCROLLABLE or LV_DIR_NONE"
        )

    for widget_call in ("lv_obj_create", "lv_label_create", "lv_obj_set_flex_flow"):
        if widget_call not in pw_code:
            errors.append(
                f"keyboard_gui_passwords.c: graphical screens must use {widget_call}"
            )
    prepare_body = _c_function_body(pw_code, "password_gui_prepare")
    if prepare_body is None:
        errors.append("keyboard_gui_passwords.c: missing password_gui_prepare")
    else:
        if "password_gui_create()" not in prepare_body or \
                "if (!created)" not in prepare_body or \
                "self->user_ctx = NULL" not in prepare_body or \
                "return ESP_ERR_NO_MEM" not in prepare_body:
            errors.append(
                "keyboard_gui_passwords.c: prepare must reject failed context creation "
                "without storing a partial user_ctx"
            )
        if re.search(r"self->user_ctx\s*=\s*password_gui_create", prepare_body):
            errors.append(
                "keyboard_gui_passwords.c: prepare must not assign user_ctx before create succeeds"
            )
    post_body = _c_function_body(pw_code, "password_gui_post")
    if post_body is None:
        errors.append("keyboard_gui_passwords.c: missing password_gui_post")
    else:
        if "self->user_ctx = NULL" not in post_body or \
                "lv_obj_delete(gui->container)" not in post_body or \
                "free(gui)" not in post_body:
            errors.append(
                "keyboard_gui_passwords.c: post must clear user_ctx, delete the LVGL tree "
                "and free the context"
            )
        if "s_active_input_gui = NULL" not in post_body:
            errors.append(
                "keyboard_gui_passwords.c: post must clear the active input context before free"
            )
    create_body = _c_function_body(pw_code, "password_gui_create")
    if create_body is None or "fail:" not in create_body or \
            "lv_obj_delete(gui->container)" not in create_body or \
            "free(gui)" not in create_body:
        errors.append(
            "keyboard_gui_passwords.c: create must destroy its partial tree on allocation failure"
        )
    else:
        if not scroll_locked(create_body):
            errors.append(
                "keyboard_gui_passwords.c: container must disable scrolling with "
                "LV_OBJ_FLAG_SCROLLABLE or LV_DIR_NONE"
            )
        if not re.search(
                r"\blv_obj_add_flag\s*\(\s*[^,]+,\s*LV_OBJ_FLAG_HIDDEN\s*\)",
                create_body):
            errors.append(
                "keyboard_gui_passwords.c: container must start hidden via "
                "lv_obj_add_flag(LV_OBJ_FLAG_HIDDEN)"
            )
    poll_body = _c_function_body(pw_code, "keyboard_gui_passwords_poll")
    if poll_body is None or "menu_state_touch_activity" not in poll_body or \
            "password_gui_render" not in poll_body:
        errors.append(
            "keyboard_gui_passwords.c: poll completion must keep touching activity before render"
        )
    if len(_call_matches(pw_code, "menu_state_touch_activity")) != 2:
        errors.append(
            "keyboard_gui_passwords.c: expected central render touch plus poll completion touch"
        )
    if "menu_state_set_timeout_ms" in pw_code or "menu_state_set_timeout_ms" in picker_code:
        errors.append("password screens must not disable or extend the menu timeout")
    if "menu_state_touch_activity" not in picker_code:
        errors.append("keyboard_gui_password_picker.c: picker open must keep its activity touch")

    typing_body = _c_function_body(pw_code, "keyboard_gui_passwords_is_typing")
    if typing_body is None:
        errors.append("keyboard_gui_passwords.c: missing keyboard_gui_passwords_is_typing")
    gui_update_body = _c_function_body(gui_code, "keyboard_gui_update")
    if gui_update_body is None:
        errors.append("keyboard_gui.c: missing keyboard_gui_update")
    else:
        poll_pos = gui_update_body.find("keyboard_gui_passwords_poll")
        typing_pos = gui_update_body.find("keyboard_gui_passwords_is_typing")
        timeout_pos = gui_update_body.find("menu_state_update_timeout")
        if min(poll_pos, typing_pos, timeout_pos) < 0 or \
                not (poll_pos < typing_pos < timeout_pos):
            errors.append(
                "keyboard_gui.c: keyboard_gui_update must pause timeout while password typing"
            )
    rate_body = _c_function_body(gui_code, "keyboard_gui_set_update_rate")
    apply_body = _c_function_body(gui_code, "update_lvgl_timer_apply")
    if rate_body is None:
        errors.append("keyboard_gui.c: missing keyboard_gui_set_update_rate")
    else:
        if _call_matches(gui_code, "menu_state_suspend_timeout") or \
                _call_matches(gui_code, "menu_state_resume_timeout"):
            errors.append(
                "keyboard_gui.c: update-rate transitions must route through "
                "menu_state_update_rate_changed"
            )
        old_period = re.search(
            r"\bold_period_ms\s*=\s*s_current_update_period_ms\b", rate_body
        )
        set_base_call = re.search(
            r"\bgui_refresh_scheduler_set_base\s*\(\s*&s_refresh_scheduler\s*,"
            r"\s*period_ms\s*\)", rate_body
        )
        period_update = re.search(
            r"\bs_current_update_period_ms\s*=\s*period_ms\b", rate_body
        )
        zero_change = re.search(
            r"\bmenu_state_update_rate_changed\s*\(\s*old_period_ms\s*,\s*0\s*\)",
            rate_body,
        )
        nonzero_change = re.search(
            r"\bmenu_state_update_rate_changed\s*\(\s*old_period_ms\s*,\s*period_ms\s*\)",
            rate_body,
        )
        required = (
            old_period, set_base_call, period_update,
            zero_change, nonzero_change,
        )
        if any(match is None for match in required):
            errors.append(
                "keyboard_gui.c: keyboard_gui_set_update_rate must capture old period, "
                "apply the base rate via the scheduler and call "
                "menu_state_update_rate_changed after timer transitions"
            )
        else:
            if not (old_period.start() < set_base_call.start() <
                    period_update.start() < zero_change.start()):
                errors.append(
                    "keyboard_gui.c: suspend transition must run after current period "
                    "update and scheduler apply"
                )
            if not (
                old_period.start() < set_base_call.start() < period_update.start()
                < nonzero_change.start()
            ):
                errors.append(
                    "keyboard_gui.c: resume/rate transition must run after timer restart "
                    "and current period update"
                )
            failure_guard = re.search(
                r"\bif\s*\([^)]*ret\s*!=\s*ESP_OK[^)]*\)\s*\{"
                r"[^{}]*return\s+ret\s*;\s*\}",
                rate_body[set_base_call.end():period_update.start()],
            )
            if failure_guard is None:
                errors.append(
                    "keyboard_gui.c: update period must not change when timer apply fails"
                )
            zero_branch = rate_body[period_update.start():zero_change.start()]
            if "menu_enter_feedback_cancel" not in zero_branch:
                errors.append(
                    "keyboard_gui.c: suspending updates (rate 0) must cancel active feedback"
                )
        if re.search(r"\besp_timer_(?:stop|start_periodic)\s*\(", rate_body):
            errors.append(
                "keyboard_gui.c: timer stop/start must stay in the shared scheduler apply hook"
            )
    if apply_body is None:
        errors.append("keyboard_gui.c: missing update_lvgl_timer_apply")
    else:
        stop_call = re.search(r"\besp_timer_stop\s*\(\s*s_update_timer\s*\)", apply_body)
        start_call = re.search(
            r"\besp_timer_start_periodic\s*\(\s*s_update_timer\s*,", apply_body
        )
        if stop_call is None or start_call is None:
            errors.append(
                "keyboard_gui.c: update_lvgl_timer_apply must stop/start s_update_timer"
            )
        else:
            stop_guard = re.search(
                r"\bif\s*\([^)]*ret\s*!=\s*ESP_OK[^)]*\)\s*\{"
                r"[^{}]*return\s+ret\s*;\s*\}",
                apply_body[stop_call.end():start_call.start()],
            )
            start_guard = re.search(
                r"\bif\s*\(",
                apply_body[start_call.end():],
            )
            if stop_guard is None or start_guard is None:
                errors.append(
                    "keyboard_gui.c: timer apply must guard stop/start failures"
                )
    get_rate_body = _c_function_body(gui_code, "keyboard_gui_get_update_rate")
    if get_rate_body is None or "s_current_update_period_ms" not in get_rate_body:
        errors.append(
            "keyboard_gui.c: keyboard_gui_get_update_rate must return the logical base period"
        )
    for func in ("keyboard_gui_begin_transient_refresh",
                 "keyboard_gui_end_transient_refresh"):
        body = _c_function_body(gui_code, func)
        if body is None:
            errors.append(f"keyboard_gui.c: missing {func}")
        elif func.endswith("begin_transient_refresh"):
            if "gui_refresh_scheduler_begin_fast" not in body:
                errors.append(
                    "keyboard_gui.c: begin transient refresh must use the shared scheduler"
                )
        elif "gui_refresh_scheduler_end_fast" not in body:
            errors.append(
                "keyboard_gui.c: end transient refresh must restore via the shared scheduler"
            )

_PASSWORD_ICON_ITEMS = (
    ("Passwords", "password_icon"),
    ("Add Password", "password_add_icon"),
    ("Input Password", "password_input_icon"),
    ("Delete Password", "password_delete_icon"),
)


_EXPECTED_ICON_FORMATS = {
    "advanced_icon.c": ("LV_COLOR_FORMAT_RGB565", 76, 76, 5776 * 2),
    "battery_charge.c": ("LV_COLOR_FORMAT_RGB565", 45, 45, 2025 * 2),
    "battery_normal.c": ("LV_COLOR_FORMAT_RGB565", 45, 45, 2025 * 2),
    "bluetooth_icon.c": ("LV_COLOR_FORMAT_RGB565", 76, 76, 5776 * 2),
    "bluetooth_off.c": ("LV_COLOR_FORMAT_RGB565", 45, 45, 2025 * 2),
    "bluetooth_on.c": ("LV_COLOR_FORMAT_A8", 45, 45, 2025),
    "bluetooth_pc_pair_icon.c": ("LV_COLOR_FORMAT_RGB565A8", 76, 76, 5776 * 3),
    "bluetooth_target.c": ("LV_COLOR_FORMAT_A8", 76, 76, 5776),
    "games_icon.c": ("LV_COLOR_FORMAT_RGB565", 76, 76, 5776 * 2),
    "info_icon.c": ("LV_COLOR_FORMAT_RGB565", 76, 76, 5776 * 2),
    "keyboard_icon.c": ("LV_COLOR_FORMAT_RGB565", 76, 76, 5776 * 2),
    "keyboard_lock_icon.c": ("LV_COLOR_FORMAT_RGB565A8", 76, 76, 5776 * 3),
    "keyboard_logging_icon.c": ("LV_COLOR_FORMAT_RGB565A8", 76, 76, 5776 * 3),
    "keyboard_meter_icon.c": ("LV_COLOR_FORMAT_RGB565A8", 76, 76, 5776 * 3),
    "keyboard_reset_meter_banner.c": ("LV_COLOR_FORMAT_RGB565", 228, 76, 17328 * 2),
    "keyboard_reset_meter_icon.c": ("LV_COLOR_FORMAT_RGB565A8", 76, 76, 5776 * 3),
    "led_icon.c": ("LV_COLOR_FORMAT_RGB565", 76, 76, 5776 * 2),
    "led_pattern_icon.c": ("LV_COLOR_FORMAT_RGB565A8", 76, 76, 5776 * 3),
    "lower_case_letter.c": ("LV_COLOR_FORMAT_RGB565", 45, 45, 2025 * 2),
    "password_add_icon.c": ("LV_COLOR_FORMAT_RGB565A8", 76, 76, 5776 * 3),
    "password_delete_icon.c": ("LV_COLOR_FORMAT_RGB565A8", 76, 76, 5776 * 3),
    "password_icon.c": ("LV_COLOR_FORMAT_RGB565A8", 76, 76, 5776 * 3),
    "password_input_icon.c": ("LV_COLOR_FORMAT_RGB565A8", 76, 76, 5776 * 3),
    "plug_on.c": ("LV_COLOR_FORMAT_A8", 45, 45, 2025),
    "snake_icon.c": ("LV_COLOR_FORMAT_RGB565", 76, 76, 5776 * 2),
    "switch_icon.c": ("LV_COLOR_FORMAT_RGB565A8", 76, 76, 5776 * 3),
    "upper_case_letter.c": ("LV_COLOR_FORMAT_RGB565", 45, 45, 2025 * 2),
    "wifi_icon.c": ("LV_COLOR_FORMAT_RGB565", 76, 76, 5776 * 2),
    "wifi_off.c": ("LV_COLOR_FORMAT_RGB565", 45, 45, 2025 * 2),
    "wifi_on.c": ("LV_COLOR_FORMAT_RGB565", 45, 45, 2025 * 2),
    "wifi_setting_icon.c": ("LV_COLOR_FORMAT_RGB565", 76, 76, 5776 * 2),
}


def _parse_icon_array(code, symbol):
    match = re.search(
        r"uint8_t\s+" + symbol + r"_map\[\]\s*=\s*\{(.*?)\n\};",
        code,
        re.S,
    )
    if match is None:
        return None
    return bytes(
        int(hex_byte, 16)
        for hex_byte in re.findall(r"0x([0-9a-fA-F]{2})", match.group(1))
    )


def _check_a8_icon(errors, icons_dir, symbol, filename, w, h, min_pixels):
    icon_path = icons_dir / filename
    if not icon_path.is_file():
        errors.append(f"icons: missing icons/{filename}")
        return None
    code = strip_c(icon_path.read_text(encoding="utf-8"))
    expected = (
        (r"const\s+lv_image_dsc_t\s+" + symbol + r"\s*=", "image descriptor"),
        (r"\.header\.cf\s*=\s*LV_COLOR_FORMAT_A8\s*,", "A8 color format"),
        (r"\.header\.magic\s*=\s*LV_IMAGE_HEADER_MAGIC\s*,", "image header magic"),
        (r"\.header\.w\s*=\s*" + str(w) + r"\s*,", f"width {w}"),
        (r"\.header\.h\s*=\s*" + str(h) + r"\s*,", f"height {h}"),
        (r"\.data_size\s*=\s*" + str(w * h) + r"\s*,", f"data_size {w * h}"),
        (r"\.data\s*=\s*" + symbol + r"_map\s*,", "map data pointer"),
    )
    for pattern, description in expected:
        if not re.search(pattern, code):
            errors.append(f"{filename}: missing {description}")
    data = _parse_icon_array(code, symbol)
    if data is None:
        errors.append(f"{filename}: missing {symbol}_map array")
        return None
    if len(data) != w * h:
        errors.append(f"{filename}: expected {w * h} bytes, found {len(data)}")
        return None
    nonzero = [value for value in data if value]
    if len(nonzero) < min_pixels:
        errors.append(
            f"{filename}: alpha mask appears blank or too small ({len(nonzero)} pixels)"
        )
    if any(0 < value < 8 for value in data):
        errors.append(f"{filename}: alpha below threshold 8 remains in A8 mask")
    if max(data) != 255:
        errors.append(f"{filename}: expected full-opacity mask pixels")
    return data


def check_board_flash_and_partition_invariants(root, errors):
    defaults_path = root / "sdkconfig.defaults"
    sdkconfig_path = root / "sdkconfig"
    partitions_path = root / "partitions.csv"
    for label, path in (
        ("sdkconfig.defaults", defaults_path),
        ("sdkconfig", sdkconfig_path),
        ("partitions.csv", partitions_path),
    ):
        if not path.is_file():
            errors.append(f"board layout: missing {label}")
    if any(not path.is_file() for path in (defaults_path, sdkconfig_path, partitions_path)):
        return

    flash_size_selection = re.compile(
        r"CONFIG_ESPTOOLPY_FLASHSIZE_(?:1MB|2MB|4MB|16MB|32MB|64MB|128MB)=y"
    )

    def reject_conflicting_flash_size(label, lines):
        for line in sorted(lines):
            if flash_size_selection.fullmatch(line):
                errors.append(f"{label}: conflicting flash size selection {line!r}")
            elif line.startswith('CONFIG_ESPTOOLPY_FLASHSIZE="') and line != (
                'CONFIG_ESPTOOLPY_FLASHSIZE="8MB"'
            ):
                errors.append(f"{label}: conflicting flash size string {line!r}")

    defaults_lines = set(defaults_path.read_text(encoding="utf-8").splitlines())
    for line in (
        "CONFIG_ESPTOOLPY_FLASHSIZE_4MB=",
        "CONFIG_ESPTOOLPY_FLASHSIZE_8MB=y",
        'CONFIG_ESPTOOLPY_FLASHSIZE="8MB"',
        "CONFIG_ESPTOOLPY_FLASHSIZE_DETECT=y",
    ):
        if line not in defaults_lines:
            errors.append(f"sdkconfig.defaults: missing {line!r}")
    reject_conflicting_flash_size("sdkconfig.defaults", defaults_lines)

    sdkconfig_lines = set(sdkconfig_path.read_text(encoding="utf-8").splitlines())
    for line in (
        "# CONFIG_ESPTOOLPY_FLASHSIZE_4MB is not set",
        "CONFIG_ESPTOOLPY_FLASHSIZE_8MB=y",
        'CONFIG_ESPTOOLPY_FLASHSIZE="8MB"',
        "CONFIG_TINYUSB_HID_COUNT=3",
    ):
        if line not in sdkconfig_lines:
            errors.append(f"sdkconfig: missing {line!r}")
    reject_conflicting_flash_size("sdkconfig", sdkconfig_lines)

    partitions = {}
    for raw_line in partitions_path.read_text(encoding="utf-8").splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        fields = [field.strip() for field in line.split(",")]
        if len(fields) < 5:
            errors.append(f"partitions.csv: malformed row {raw_line!r}")
            continue
        name, kind, subtype, offset_text, size_text = fields[:5]
        try:
            offset = int(offset_text, 0)
            size = int(size_text, 0)
        except ValueError:
            errors.append(f"partitions.csv: non-numeric offset/size in {raw_line!r}")
            continue
        partitions[name] = (kind, subtype, offset, size)

    expected = {
        "nvs": ("data", "nvs", 0x9000, 0x4000),
        "otadata": ("data", "ota", 0xD000, 0x2000),
        "phy_init": ("data", "phy", 0xF000, 0x1000),
        "ota_0": ("app", "ota_0", 0x10000, 0x3F0000),
        "ota_1": ("app", "ota_1", 0x400000, 0x3F0000),
    }
    for name, (kind, subtype, offset, size) in expected.items():
        actual = partitions.get(name)
        if actual != (kind, subtype, offset, size):
            errors.append(
                f"partitions.csv: {name} is {actual!r}, expected "
                f"{(kind, subtype, offset, size)!r}"
            )
    for name in sorted(set(partitions) - set(expected)):
        errors.append(f"partitions.csv: unexpected partition {name!r}")

    for name, (_kind, _subtype, offset, size) in partitions.items():
        if offset % 0x1000 or size % 0x1000:
            errors.append(f"partitions.csv: {name} is not 4KB aligned")
        if offset + size > 0x800000:
            errors.append(f"partitions.csv: {name} exceeds 8MB flash")

    ordered = sorted(partitions.items(), key=lambda item: item[1][2])
    for (first_name, (_, _, first_offset, first_size)), (
        second_name,
        (_, _, second_offset, _),
    ) in zip(ordered, ordered[1:]):
        if first_offset + first_size > second_offset:
            errors.append(
                f"partitions.csv: {first_name} overlaps {second_name}"
            )


def check_ble_connection_limit_config(root, errors):
    config_paths = {
        "sdkconfig": root / "sdkconfig",
        "sdkconfig.defaults": root / "sdkconfig.defaults",
        "tools/unit-test-app/sdkconfig": root / "tools" / "unit-test-app" / "sdkconfig",
    }
    parsed = {}
    for label, path in config_paths.items():
        if not path.is_file():
            errors.append(f"{label}: missing BLE connection config file")
            continue
        text = path.read_text(encoding="utf-8")
        assignments = {}
        for raw_line in text.splitlines():
            line = raw_line.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            key, value = line.split("=", 1)
            if key in assignments:
                errors.append(f"{label}: duplicate config key {key}")
            assignments[key] = value
        parsed[label] = (text, assignments)

    required = {
        "sdkconfig": {
            "CONFIG_BT_ACL_CONNECTIONS": "6",
            "CONFIG_BT_CTRL_BLE_MAX_ACT": "8",
            "CONFIG_BT_CTRL_BLE_MAX_ACT_EFF": "8",
            "CONFIG_BT_SMP_MAX_BONDS": "15",
        },
        "sdkconfig.defaults": {
            "CONFIG_BT_ACL_CONNECTIONS": "6",
            "CONFIG_BT_CTRL_BLE_MAX_ACT": "8",
            "CONFIG_BT_CTRL_BLE_MAX_ACT_EFF": "8",
            "CONFIG_BT_SMP_MAX_BONDS": "15",
        },
        "tools/unit-test-app/sdkconfig": {
            "CONFIG_BT_ACL_CONNECTIONS": "6",
            "CONFIG_BT_CTRL_BLE_MAX_ACT": "8",
            "CONFIG_BT_CTRL_BLE_MAX_ACT_EFF": "8",
        },
    }
    for label, expected in required.items():
        if label not in parsed:
            continue
        _text, assignments = parsed[label]
        for key, value in expected.items():
            actual = assignments.get(key)
            if actual != value:
                errors.append(
                    f"{label}: {key} is {actual!r}, expected {value!r}"
                )

    legacy_keys = (
        "CONFIG_BTDM_CONTROLLER_BLE_MAX_CONN",
        "CONFIG_BTDM_CONTROLLER_BLE_MAX_CONN_EFF",
        "CONFIG_BTDM_CONTROLLER_BR_EDR_MAX_ACL_CONN_EFF",
        "CONFIG_BTDM_CONTROLLER_BR_EDR_MAX_SYNC_CONN_EFF",
    )
    if "sdkconfig.defaults" in parsed:
        text, _assignments = parsed["sdkconfig.defaults"]
        for key in legacy_keys:
            if re.search(r"\b" + re.escape(key) + r"\b", text):
                errors.append(
                    f"sdkconfig.defaults: legacy BTDM max-connection key {key} present"
                )


def check_ble_device_connection_capacity(root, errors):
    path = root / "components" / "ble" / "ble_device.c"
    if not path.is_file():
        errors.append("ble_device.c: missing file")
        return
    code = strip_c(path.read_text(encoding="utf-8"))
    for func_name, count_name in (
        ("ble_get_connection_count", "&connected"),
        ("ble_update_conn_params", "&count"),
    ):
        body = _c_function_body(code, func_name)
        if body is None:
            errors.append(f"ble_device.c: missing function {func_name}")
            continue
        if re.search(r"\bconnections\s*\[\s*\d+\s*\]", body):
            errors.append(
                f"ble_device.c: {func_name} must size connections from CONFIG_BT_ACL_CONNECTIONS"
            )
        if not re.search(
            r"\besp_hidd_conn_info_t\s+connections\s*\[\s*CONFIG_BT_ACL_CONNECTIONS\s*\]",
            body,
        ):
            errors.append(
                f"ble_device.c: {func_name} connections array must use CONFIG_BT_ACL_CONNECTIONS"
            )
        call = re.search(
            r"\besp_hidd_dev_get_connections\s*\(([^;]*)\)\s*;",
            body,
        )
        args = [arg.strip() for arg in call.group(1).split(",")] if call else []
        if len(args) != 4 or args[3] != count_name:
            errors.append(
                f"ble_device.c: {func_name} must call esp_hidd_dev_get_connections with {count_name}"
            )
        elif args[2] != "CONFIG_BT_ACL_CONNECTIONS":
            errors.append(
                f"ble_device.c: {func_name} esp_hidd_dev_get_connections max_count "
                "must use CONFIG_BT_ACL_CONNECTIONS"
            )
    if re.search(r"\bconnections\s*\[\s*4\s*\]", code):
        errors.append("ble_device.c: hard-coded connections[4] is forbidden")
    if re.search(r"\besp_hidd_dev_get_connections\s*\([^;]*,\s*\d+\s*,", code):
        errors.append(
            "ble_device.c: hard-coded esp_hidd_dev_get_connections max_count is forbidden"
        )


def check_password_menu_cleanup_invariants(root, errors):
    display_dir = root / "components" / "display"
    icons_dir = display_dir / "icons"
    menu_path = display_dir / "menu_state_machine.c"
    gui_path = display_dir / "keyboard_gui_passwords.c"
    cmake_path = display_dir / "CMakeLists.txt"
    generator_path = root / "tools" / "generate_password_icons.py"
    for label, path in (
        ("menu_state_machine.c", menu_path),
        ("keyboard_gui_passwords.c", gui_path),
        ("CMakeLists.txt", cmake_path),
        ("generate_password_icons.py", generator_path),
    ):
        if not path.is_file():
            errors.append(f"password menu cleanup: missing {label}")
            return

    if (icons_dir / "password_list_icon.c").exists():
        errors.append(
            "components/display/icons/password_list_icon.c: unused List Passwords icon must be removed"
        )
    if "password_list_icon" in cmake_path.read_text(encoding="utf-8"):
        errors.append("CMakeLists.txt: removed password_list_icon.c source remains")

    forbidden_tokens = (
        "PW_GUI_LIST",
        "keyboard_gui_prepare_passwords_list",
        "password_list_icon",
        "List Passwords",
    )
    scan_paths = []
    for suffix in ("*.c", "*.h"):
        scan_paths.extend(sorted(display_dir.rglob(suffix)))
    scan_paths.append(generator_path)
    scan_paths.extend(sorted((root / "tests").glob("*.c")))
    for path in scan_paths:
        code = path.read_text(encoding="utf-8")
        for token in forbidden_tokens:
            if token in code:
                errors.append(
                    f"{path.relative_to(root)}: removed List Passwords token {token!r} remains"
                )
    for name in ("README.md", "README_CN.md"):
        doc_path = root / name
        if doc_path.is_file():
            text = doc_path.read_text(encoding="utf-8")
            for token in ("List Passwords", "密码列表"):
                if token in text:
                    errors.append(f"{name}: removed List Passwords entry {token!r} remains")

    menu_raw = menu_path.read_text(encoding="utf-8")
    creates = dict(
        re.findall(
            r'struct\s+menu_item\s*\*\s*(\w+)\s*=\s*menu_item_create\s*\(\s*"([^"]+)"',
            menu_raw,
        )
    )
    added = re.findall(
        r"\bmenu_item_add_child\s*\(\s*passwords_menu\s*,\s*(\w+)\s*\)", menu_raw
    )
    submenu_items = [creates.get(variable) for variable in added]
    if submenu_items != ["Add Password", "Input Password", "Delete Password"]:
        errors.append(
            "menu_state_machine.c: Passwords submenu must contain exactly "
            "Add Password, Input Password, Delete Password in order "
            f"(found {submenu_items})"
        )

    gui = strip_c(gui_path.read_text(encoding="utf-8"))
    render_body = _c_function_body(gui, "password_gui_render")
    if render_body is None:
        errors.append("keyboard_gui_passwords.c: missing password_gui_render")
    else:
        for mode in ("PW_GUI_INPUT", "PW_GUI_PICKER", "PW_GUI_DELETE"):
            if f"case {mode}:" not in render_body:
                errors.append(
                    f"keyboard_gui_passwords.c: password_gui_render must keep {mode}"
                )
        if render_body.count("password_gui_render_list(gui)") != 3:
            errors.append(
                "keyboard_gui_passwords.c: Input/Picker/Delete list screens must all "
                "use the shared password_gui_render_list"
            )
    for func_name in (
        "password_gui_load_select",
        "password_gui_load_picker",
        "password_gui_render_list",
        "password_gui_action_input",
        "password_gui_action_delete",
        "password_gui_action_picker",
    ):
        if _c_function_body(gui, func_name) is None:
            errors.append(f"keyboard_gui_passwords.c: missing shared helper {func_name}")
    load_select_body = _c_function_body(gui, "password_gui_load_select") or ""
    load_picker_body = _c_function_body(gui, "password_gui_load_picker") or ""
    if "password_gui_load_entries_timed" not in load_select_body:
        errors.append(
            "keyboard_gui_passwords.c: Input/Delete list loading must use the shared "
            "password_gui_load_entries_timed"
        )
    if "password_gui_load_entries_timed" not in load_picker_body:
        errors.append(
            "keyboard_gui_passwords.c: Picker list loading must use the shared "
            "password_gui_load_entries_timed"
        )
    for symbol in ("keyboard_gui_prepare_passwords_input",
                   "keyboard_gui_prepare_passwords_delete",
                   "keyboard_gui_passwords_prepare_picker"):
        if symbol not in gui:
            errors.append(f"keyboard_gui_passwords.c: missing {symbol}")

    generated_icons = {
        path.name
        for path in icons_dir.glob("password*.c")
        if "icon" in path.name
    }
    expected_generated = {
        "password_icon.c",
        "password_add_icon.c",
        "password_input_icon.c",
        "password_delete_icon.c",
    }
    if generated_icons != expected_generated:
        errors.append(
            "components/display/icons: generated Password icon set must be exactly "
            f"the four remaining icons (found {sorted(generated_icons)})"
        )


def check_password_icon_invariants(root, errors):
    display_dir = root / "components" / "display"
    icons_dir = display_dir / "icons"
    cmake_path = display_dir / "CMakeLists.txt"
    icons_hdr_path = display_dir / "private_include" / "menu_icons.h"
    menu_path = display_dir / "menu_state_machine.c"
    nonleaf_path = display_dir / "keyboard_gui_nonleaf_menu.c"
    storage_path = icons_dir / "ICON_STORAGE.md"
    generator_path = root / "tools" / "generate_password_icons.py"
    info_path = display_dir / "keyboard_gui_keyboard_info.c"
    stale_license_path = icons_dir / "LUCIDE_LICENSE.txt"

    required_files = (
        ("components/display/CMakeLists.txt", cmake_path),
        ("components/display/private_include/menu_icons.h", icons_hdr_path),
        ("components/display/menu_state_machine.c", menu_path),
        ("components/display/keyboard_gui_keyboard_info.c", info_path),
        ("components/display/icons/ICON_STORAGE.md", storage_path),
        ("tools/generate_password_icons.py", generator_path),
    )
    missing = False
    for label, path in required_files:
        if not path.is_file():
            errors.append(f"password icons: missing {label}")
            missing = True
    if stale_license_path.exists():
        errors.append(
            "components/display/icons: stale third-party Password icon notice "
            "must be removed (custom GPL artwork only)"
        )
    if missing:
        return

    cmake = cmake_path.read_text(encoding="utf-8")
    header_raw = icons_hdr_path.read_text(encoding="utf-8")
    header = strip_c(header_raw)
    menu = menu_path.read_text(encoding="utf-8")
    storage_text = storage_path.read_text(encoding="utf-8")
    info = strip_c(info_path.read_text(encoding="utf-8"))
    generator = generator_path.read_text(encoding="utf-8")

    if "lucide" in generator.lower() or "lucide" in header_raw.lower():
        errors.append("password icons: stale third-party source reference remains")
    if "lucide" in storage_text.lower():
        errors.append("ICON_STORAGE.md: stale third-party Password notice remains")

    for token in (
        "GPL-3.0-or-later",
        "LV_COLOR_FORMAT_RGB565A8",
        "17328",
        "SUPERSAMPLE = 4",
        "ALPHA_THRESHOLD = 8",
        "IMAGE_W = 76",
        "IMAGE_H = 76",
        "TILE_RADIUS = 9.0",
        "TILE_COLOR = \"#1E3247\"",
        "OUTLINE = \"#0B1622\"",
        "WARM_WHITE = \"#F5F0E5\"",
        "WARM_WHITE_SHADE = \"#D8D0BF\"",
        "GOLD = \"#F2BE4A\"",
        "GOLD_SHADE = \"#C98A26\"",
        "SHADOW_RGB = (6, 14, 24)",
        "SHADOW_OPACITY = 0.22",
        "SHADOW_OFFSET = (1.2, 1.5)",
        "SHADOW_SIGMA = 0.8",
        "GLYPH_SVGS",
        "TILE_SVGS",
        "TILE_COLORS",
        "GLYPH_PALETTES",
        "#1E3247",
        "#0B1622",
        "#F5F0E5",
        "#D8D0BF",
        "#F2BE4A",
        "#C98A26",
        "issue #83",
        "Embedded SVG SHA-256",
        "no third-party",
    ):
        if token not in generator:
            errors.append(f"generate_password_icons.py: missing {token!r}")
    for legacy in (
        "#35546F", "#29BAD6", "#1E3A5C", "#5FC7AA", "#D24A3D",
        "#122334", "#F7C13A", "#FFE88A", "#D18A14", "#FCF8EC",
        "#1F7FC4", "#155E98", "#1E3955", "#31577A", "#FFF6F0",
        "#FFCFC4", "#BFE7F5", "Variant B",
    ):
        if legacy in generator:
            errors.append(
                f"generate_password_icons.py: superseded #81 Variant B color/token {legacy!r} remains"
            )
    if re.search(r"\b(?:urllib|requests|urlopen|http\.client)\b", generator):
        errors.append("generate_password_icons.py: must not fetch external assets")
    if re.search(
        r"linearGradient|radialGradient|url\(#|<filter|feGaussianBlur|"
        r"gradient|gloss|highlight",
        generator,
        re.I,
    ):
        errors.append(
            "generate_password_icons.py: #83 tiles/glyphs must be flat matte artwork"
        )

    expected_icons = tuple(
        (symbol, item_text) for item_text, symbol in _PASSWORD_ICON_ITEMS
    )
    symbols = [symbol for symbol, _ in expected_icons]
    svg_digests = {}
    try:
        spec = importlib.util.spec_from_file_location(
            "generate_password_icons", generator_path
        )
        generator_module = importlib.util.module_from_spec(spec)
        previous_bytecode = sys.dont_write_bytecode
        sys.dont_write_bytecode = True
        try:
            spec.loader.exec_module(generator_module)
        finally:
            sys.dont_write_bytecode = previous_bytecode
    except Exception as exc:  # pragma: no cover - reported as a static failure
        errors.append(
            f"generate_password_icons.py: cannot load embedded SVG sources ({exc})"
        )
        generator_module = None
    if generator_module is not None:
        if tuple(getattr(generator_module, "ICONS", ())) != expected_icons:
            errors.append(
                "generate_password_icons.py: ICONS must match the four Password menu entries"
            )
        for attribute, expected in (
            ("IMAGE_W", 76),
            ("IMAGE_H", 76),
            ("SUPERSAMPLE", 4),
            ("ALPHA_THRESHOLD", 8),
            ("RGB565_BYTES", 11552),
            ("ALPHA_BYTES", 5776),
            ("DATA_SIZE", 17328),
            ("TILE_RADIUS", 9.0),
            ("TILE_COLOR", "#1E3247"),
            ("OUTLINE", "#0B1622"),
            ("WARM_WHITE", "#F5F0E5"),
            ("WARM_WHITE_SHADE", "#D8D0BF"),
            ("GOLD", "#F2BE4A"),
            ("GOLD_SHADE", "#C98A26"),
            ("SHADOW_RGB", (6, 14, 24)),
            ("SHADOW_OPACITY", 0.22),
            ("SHADOW_OFFSET", (1.2, 1.5)),
            ("SHADOW_SIGMA", 0.8),
        ):
            if getattr(generator_module, attribute, None) != expected:
                errors.append(
                    f"generate_password_icons.py: {attribute} must be {expected}"
                )
        glyphs = getattr(generator_module, "GLYPH_SVGS", {})
        if set(glyphs) != set(symbols):
            errors.append(
                "generate_password_icons.py: GLYPH_SVGS must define exactly "
                "the four Password icons"
            )
        expected_tiles = {symbol: "#1E3247" for symbol in symbols}
        if getattr(generator_module, "TILE_COLORS", {}) != expected_tiles:
            errors.append(
                "generate_password_icons.py: all four TILE_COLORS must share one "
                "unified neutral #1E3247 tile"
            )
        allowed_fill_colors = {"#F5F0E5", "#D8D0BF", "#F2BE4A", "#C98A26"}
        expected_palettes = {
            "password_icon": {"gold": "#F2BE4A", "gold_shade": "#C98A26"},
            "password_add_icon": {
                "gold": "#F2BE4A",
                "gold_shade": "#C98A26",
                "badge": "#F5F0E5",
            },
            "password_input_icon": {
                "body": "#F5F0E5",
                "accent": "#F2BE4A",
                "shade": "#D8D0BF",
            },
            "password_delete_icon": {"body": "#F5F0E5", "accent": "#F2BE4A"},
        }
        palettes = getattr(generator_module, "GLYPH_PALETTES", {})
        if palettes != expected_palettes:
            errors.append(
                "generate_password_icons.py: GLYPH_PALETTES must match the #83 "
                "unified neutral warm-white/gold palettes (max 3 fill tones per icon)"
            )
        for symbol, palette in palettes.items():
            fill_tones = set(palette.values()) if isinstance(palette, dict) else set()
            if not fill_tones <= allowed_fill_colors:
                errors.append(
                    f"generate_password_icons.py: {symbol} palette uses disallowed color(s) "
                    f"{sorted(fill_tones - allowed_fill_colors)}"
                )
            if len(fill_tones) > 3:
                errors.append(
                    f"generate_password_icons.py: {symbol} exceeds 3 fill tones "
                    f"({len(fill_tones)})"
                )
        tile_svgs = getattr(generator_module, "TILE_SVGS", {})
        if set(tile_svgs) != set(symbols):
            errors.append(
                "generate_password_icons.py: TILE_SVGS must define exactly "
                "the four Password icons"
            )
        for symbol in symbols:
            tile_body = tile_svgs.get(symbol, "")
            if f'fill="{expected_tiles[symbol]}"' not in tile_body:
                errors.append(
                    f"generate_password_icons.py: {symbol} tile must use the unified "
                    "neutral tile color"
                )
            if 'rx="9"' not in tile_body:
                errors.append(
                    f"generate_password_icons.py: {symbol} tile must use corner radius 9"
                )
            if "url(#" in tile_body or "opacity" in tile_body or "<path" in tile_body:
                errors.append(
                    f"generate_password_icons.py: {symbol} tile must be flat matte "
                    "(no gradient/sheen/rim)"
                )
            body = glyphs.get(symbol, "")
            if not re.search(r'<[^>]+fill="#', body):
                errors.append(
                    f"generate_password_icons.py: {symbol} glyph must use filled SVG shapes"
                )
            if re.search(
                r"linearGradient|radialGradient|url\(#|<filter|feGaussianBlur|"
                r"gradient|gloss|highlight|opacity=",
                body,
                re.I,
            ):
                errors.append(
                    f"generate_password_icons.py: {symbol} glyph must use flat fills "
                    "(no gradient/gloss/highlight/url markers)"
                )
            if body.count('fill="none"') > 4:
                errors.append(
                    f"generate_password_icons.py: {symbol} glyph looks like an outline drawing"
                )
            if "#0B1622" not in body:
                errors.append(
                    f"generate_password_icons.py: {symbol} glyph must use the shared dark-navy contour"
                )
            svg_colors = set(
                re.findall(r'(?:fill|stroke)="(#[0-9A-Fa-f]{6})"', body)
            )
            if not svg_colors <= (allowed_fill_colors | {"#0B1622"}):
                errors.append(
                    f"generate_password_icons.py: {symbol} glyph uses outside-palette "
                    f"color(s) {sorted(svg_colors - allowed_fill_colors - {'#0B1622'})}"
                )
            fill_colors = set(re.findall(r'fill="(#[0-9A-Fa-f]{6})"', body)) - {"#0B1622"}
            if len(fill_colors) > 3:
                errors.append(
                    f"generate_password_icons.py: {symbol} glyph uses more than 3 fill tones"
                )
        digest_function = getattr(generator_module, "svg_sha256", None)
        if callable(digest_function):
            for symbol in symbols:
                digest = digest_function(symbol)
                svg_digests[symbol] = digest
                if digest not in storage_text:
                    errors.append(
                        f"ICON_STORAGE.md: missing embedded SVG SHA-256 for {symbol}"
                    )
        else:
            errors.append("generate_password_icons.py: missing svg_sha256()")

    for token in (
        "A8",
        "RGB565A8",
        "17328",
        "11552",
        "5776",
        "0x3f0000",
        "bluetooth_target",
        "bluetooth_on",
        "plug_on",
        "password_icon",
        "generate_password_icons.py",
        "GPL-3.0-or-later",
        "flat matte",
        "corner radius 9",
        "issue #83",
        "superseded",
        "#1E3247",
        "#0B1622",
        "#F5F0E5",
        "#D8D0BF",
        "#F2BE4A",
        "#C98A26",
        "key + plus",
        "Embedded SVG SHA-256",
    ):
        if token not in storage_text:
            errors.append(f"ICON_STORAGE.md: missing {token!r}")
    for legacy in ("#35546F", "#29BAD6", "#1E3A5C", "#5FC7AA", "#D24A3D"):
        if legacy in storage_text:
            errors.append(
                f"ICON_STORAGE.md: superseded #81 Variant B tile color {legacy!r} remains"
            )

    if nonleaf_path.is_file():
        nonleaf = strip_c(nonleaf_path.read_text(encoding="utf-8"))
        if "lv_label_create" not in nonleaf or "icon_img" not in nonleaf:
            errors.append(
                "keyboard_gui_nonleaf_menu.c: text fallback for icon-less items must remain"
            )
        nonleaf_functions = _extract_functions(nonleaf)
        create_menu_icon = nonleaf_functions.get("create_menu_icon", "")
        if not re.search(
            r"lv_image_set_src\(\s*img\s*,\s*icon_img\s*\)\s*;\s*"
            r"lv_obj_set_style_image_recolor\(\s*img\s*,\s*lv_color_white\(\)\s*,\s*0\s*\)\s*;",
            create_menu_icon,
        ):
            errors.append(
                "keyboard_gui_nonleaf_menu.c: menu icons must set white "
                "image_recolor unconditionally for A8 masks"
            )
        if not re.search(
            r"lv_obj_set_style_image_recolor_opa\(\s*img\s*,\s*LV_OPA_30\s*,\s*0\s*\)\s*;",
            create_menu_icon,
        ):
            errors.append(
                "keyboard_gui_nonleaf_menu.c: focused menu icon recolor_opa behavior must remain"
            )
    else:
        errors.append("missing components/display/keyboard_gui_nonleaf_menu.c")

    if not re.search(
        r"lv_image_set_src\(\s*gui->ble_status_img\s*,\s*&bluetooth_off\s*\)\s*;\s*"
        r"lv_obj_set_style_image_recolor\(\s*gui->ble_status_img\s*,\s*lv_color_white\(\)\s*,\s*0\s*\)\s*;",
        info,
    ):
        errors.append(
            "keyboard_gui_keyboard_info.c: ble_status_img must set white image_recolor for bluetooth_on A8 mask"
        )
    if not re.search(
        r"lv_image_set_src\(\s*gui->power_status_img\s*,\s*&battery_normal\s*\)\s*;\s*"
        r"lv_obj_set_style_image_recolor\(\s*gui->power_status_img\s*,\s*lv_color_white\(\)\s*,\s*0\s*\)\s*;",
        info,
    ):
        errors.append(
            "keyboard_gui_keyboard_info.c: power_status_img must set white image_recolor for plug_on A8 mask"
        )
    if not re.search(
        r"lv_image_set_src\(\s*gui->ble_status_img\s*,\s*&bluetooth_on\s*\)", info
    ):
        errors.append(
            "keyboard_gui_keyboard_info.c: bluetooth_on status icon usage must remain"
        )
    if not re.search(
        r"lv_image_set_src\(\s*gui->power_status_img\s*,\s*&plug_on\s*\)", info
    ):
        errors.append(
            "keyboard_gui_keyboard_info.c: plug_on status icon usage must remain"
        )

    if not re.search(r'menu_item_create\(\s*"Main Menu"\s*,\s*NULL\s*,', menu):
        errors.append(
            "menu_state_machine.c: root menu must remain icon-less (text fallback)"
        )

    alpha_planes = {}
    color_planes = {}
    tile_source_rgb = (0x1E, 0x32, 0x47)
    tile_r5 = (tile_source_rgb[0] * 31 + 127) // 255
    tile_g6 = (tile_source_rgb[1] * 63 + 127) // 255
    tile_b5 = (tile_source_rgb[2] * 31 + 127) // 255
    unified_tile_rgb = (
        (tile_r5 << 3) | (tile_r5 >> 2),
        (tile_g6 << 2) | (tile_g6 >> 4),
        (tile_b5 << 3) | (tile_b5 >> 2),
    )
    unified_tile_packed = (
        (tile_r5 << 11) | (tile_g6 << 5) | tile_b5
    )
    for item_text, symbol in _PASSWORD_ICON_ITEMS:
        if not re.search(
            r"\bextern\s+const\s+lv_image_dsc_t\s+" + symbol + r"\s*;", header
        ):
            errors.append(f"menu_icons.h: missing extern declaration for {symbol}")
        if not re.search(r'"icons/' + symbol + r'\.c"', cmake):
            errors.append(f"CMakeLists.txt: missing icons/{symbol}.c source")
        item_pattern = (
            r'menu_item_create\(\s*"'
            + re.escape(item_text)
            + r'"\s*,\s*&'
            + symbol
            + r"\s*,"
        )
        if not re.search(item_pattern, menu):
            errors.append(
                f"menu_state_machine.c: {item_text} must use &{symbol} instead of NULL"
            )

        icon_path = icons_dir / f"{symbol}.c"
        if not icon_path.is_file():
            errors.append(f"password icons: missing icons/{symbol}.c")
            continue
        code = icon_path.read_text(encoding="utf-8")
        if "SPDX-License-Identifier: GPL-3.0-or-later" not in code:
            errors.append(f"{symbol}.c: missing GPL-3.0-or-later SPDX header")
        if "RGB565A8" not in code:
            errors.append(f"{symbol}.c: missing full-color RGB565A8 documentation")
        if "Generated by tools/generate_password_icons.py" not in code:
            errors.append(f"{symbol}.c: missing generator provenance")
        if "Original flat matte rounded-tile pictogram" not in code:
            errors.append(f"{symbol}.c: missing flat matte rounded-tile style provenance")
        if "issue #83 neutral palette" not in code:
            errors.append(f"{symbol}.c: missing issue #83 neutral palette provenance")
        if "unified midnight-navy tile" not in code:
            errors.append(f"{symbol}.c: missing unified tile provenance")
        if "no third-party icon source" not in code:
            errors.append(f"{symbol}.c: missing no-third-party provenance")
        if "lucide" in code.lower():
            errors.append(f"{symbol}.c: stale third-party icon reference remains")
        if re.search(r"Variant B|matte palette-block|gradient|gloss|highlight", code, re.I):
            errors.append(f"{symbol}.c: superseded #81 Variant B style wording remains")
        expected_digest = svg_digests.get(symbol)
        if expected_digest and (
            f"Embedded SVG SHA-256: {expected_digest}" not in code
        ):
            errors.append(
                f"{symbol}.c: Embedded SVG SHA-256 does not match the generator artwork"
            )
        descriptor_checks = (
            (r"const\s+lv_image_dsc_t\s+" + symbol + r"\s*=", "image descriptor"),
            (r"\.header\.cf\s*=\s*LV_COLOR_FORMAT_RGB565A8\s*,", "RGB565A8 full-color format"),
            (r"\.header\.magic\s*=\s*LV_IMAGE_HEADER_MAGIC\s*,", "image header magic"),
            (r"\.header\.w\s*=\s*76\s*,", "width 76"),
            (r"\.header\.h\s*=\s*76\s*,", "height 76"),
            (r"\.data_size\s*=\s*17328\s*,", "data_size 17328"),
            (r"\.data\s*=\s*" + symbol + r"_map\s*,", "map data pointer"),
        )
        for pattern, description in descriptor_checks:
            if not re.search(pattern, code):
                errors.append(f"{symbol}.c: missing {description}")
        data = _parse_icon_array(code, symbol)
        if data is None:
            errors.append(f"{symbol}.c: missing {symbol}_map array")
            continue
        expected_bytes = 76 * 76 * 3
        if len(data) != expected_bytes:
            errors.append(
                f"{symbol}.c: expected {expected_bytes} bytes, found {len(data)}"
            )
            continue
        color_plane = data[: 76 * 76 * 2]
        alpha = data[76 * 76 * 2 :]
        alpha_planes[symbol] = alpha
        color_planes[symbol] = color_plane
        points = []
        pixel_error = False
        glyph_colors = []
        opaque_pixels = 0
        for index, alpha_value in enumerate(alpha):
            x = index % 76
            y = index // 76
            if alpha_value == 0:
                if color_plane[2 * index] or color_plane[2 * index + 1]:
                    errors.append(
                        f"{symbol}.c: transparent pixel ({x}, {y}) has nonzero RGB565 color"
                    )
                    pixel_error = True
                    break
                continue
            if alpha_value < 8:
                errors.append(
                    f"{symbol}.c: alpha below threshold 8 remains at pixel ({x}, {y})"
                )
                pixel_error = True
                break
            points.append((x, y))
            if alpha_value == 255:
                opaque_pixels += 1
            packed = color_plane[2 * index] | (color_plane[2 * index + 1] << 8)
            r5 = (packed >> 11) & 0x1F
            g6 = (packed >> 5) & 0x3F
            b5 = packed & 0x1F
            glyph_colors.append((
                (r5 << 3) | (r5 >> 2),
                (g6 << 2) | (g6 >> 4),
                (b5 << 3) | (b5 >> 2),
            ))
        if pixel_error:
            continue
        if max(alpha) != 255:
            errors.append(f"{symbol}.c: expected full-opacity tile and glyph pixels")
        if opaque_pixels < 5500 or opaque_pixels > 5740:
            errors.append(
                f"{symbol}.c: rounded tile is not filled/solid "
                f"({opaque_pixels} fully opaque pixels)"
            )
        if len(points) < 5600 or len(points) > 5760:
            errors.append(
                f"{symbol}.c: tile footprint coverage out of range ({len(points)} pixels)"
            )
        for corner_x, corner_y in ((0, 0), (75, 0), (0, 75), (75, 75)):
            if alpha[corner_y * 76 + corner_x] != 0:
                errors.append(
                    f"{symbol}.c: tile corner ({corner_x}, {corner_y}) must be transparent"
                )
        for edge_x, edge_y in ((0, 38), (75, 38), (38, 0), (38, 75)):
            if alpha[edge_y * 76 + edge_x] < 200:
                errors.append(
                    f"{symbol}.c: rounded tile must reach the canvas edge at ({edge_x}, {edge_y})"
                )
        top_xs = [x for x in range(76) if alpha[x] > 0]
        if not top_xs or min(top_xs) < 2 or max(top_xs) > 73:
            errors.append(
                f"{symbol}.c: tile top edge does not have rounded transparent corners"
            )
        xs = [x for x, _ in points]
        ys = [y for _, y in points]
        bbox = (min(xs), min(ys), max(xs), max(ys))
        if bbox != (0, 0, 75, 75):
            errors.append(
                f"{symbol}.c: tile bbox {bbox} must fill the 76x76 canvas"
            )
        unique_colors = set(glyph_colors)
        non_gray_colors = {
            color for color in unique_colors if max(color) - min(color) >= 12
        }
        if len(unique_colors) < 40 or len(non_gray_colors) < 28:
            errors.append(
                f"{symbol}.c: filled tile color plane lacks tonal range "
                f"({len(unique_colors)} unique, {len(non_gray_colors)} non-gray)"
            )
        lumas = [
            0.2126 * red + 0.7152 * green + 0.0722 * blue
            for red, green, blue in glyph_colors
        ]
        if max(lumas) - min(lumas) < 150:
            errors.append(
                f"{symbol}.c: color plane lacks multi-tone luminance range "
                f"({max(lumas) - min(lumas):.1f})"
            )
        dark_outline_pixels = sum(
            1 for red, green, blue in glyph_colors
            if max(red, green, blue) <= 100
            and max(
                abs(red - unified_tile_rgb[0]),
                abs(green - unified_tile_rgb[1]),
                abs(blue - unified_tile_rgb[2]),
            ) > 4
        )
        if dark_outline_pixels < 250:
            errors.append(
                f"{symbol}.c: missing thick dark-navy contour "
                f"({dark_outline_pixels} non-tile dark pixels)"
            )
        legacy_hue_counts = {
            "azure": sum(
                1 for red, green, blue in glyph_colors
                if blue >= 150 and blue - red >= 65 and green >= 80
            ),
            "mint": sum(
                1 for red, green, blue in glyph_colors
                if green >= 150 and green - red >= 45 and blue >= 110
            ),
            "coral": sum(
                1 for red, green, blue in glyph_colors
                if red >= 150 and red - green >= 80 and green - blue <= 45
            ),
            "blue": sum(
                1 for red, green, blue in glyph_colors
                if blue >= 140 and blue - red >= 55 and green >= 70
            ),
        }
        for hue_name, hue_count in legacy_hue_counts.items():
            if hue_count:
                errors.append(
                    f"{symbol}.c: unified neutral palette must not contain "
                    f"{hue_name} pixels ({hue_count})"
                )
        gold_pred = (
            lambda r, g, b: r >= 170 and g >= 110
            and r - g >= 15 and g - b >= 35 and b <= 170
        )
        warm_pred = (
            lambda r, g, b: min(r, g, b) >= 200 and r >= g >= b
        )
        palette_checks = {
            "password_icon": (
                ("golden key", gold_pred, 300),
            ),
            "password_add_icon": (
                ("golden key", gold_pred, 150),
                ("warm-white plus badge", warm_pred, 200),
            ),
            "password_input_icon": (
                ("warm-white keyboard body", warm_pred, 600),
                ("gold keyboard accent", gold_pred, 120),
            ),
            "password_delete_icon": (
                ("warm-white trash body", warm_pred, 400),
                ("gold trash lid/handle/ribs", gold_pred, 350),
            ),
        }
        for palette_name, palette_pred, min_pixels in palette_checks[symbol]:
            palette_matches = sum(
                1 for r, g, b in glyph_colors if palette_pred(r, g, b)
            )
            if palette_matches < min_pixels:
                errors.append(
                    f"{symbol}.c: missing {palette_name} coverage "
                    f"({palette_matches} < {min_pixels} pixels)"
                )
        warm_white_pixels = sum(
            1 for r, g, b in glyph_colors if warm_pred(r, g, b)
        )
        if symbol == "password_icon" and warm_white_pixels > 5:
            errors.append(
                f"{symbol}.c: plain Passwords key must not carry a warm-white badge "
                f"({warm_white_pixels} pixels)"
            )
        if symbol == "password_input_icon":
            warm_shade_pixels = sum(
                1 for r, g, b in glyph_colors
                if 195 <= r <= 225 and 185 <= g <= 215 and 170 <= b <= 200
                and r >= g >= b and r - b >= 15
            )
            if warm_shade_pixels < 20:
                errors.append(
                    f"{symbol}.c: missing warm-white keyboard base shade "
                    f"({warm_shade_pixels} < 20 pixels)"
                )
        probe_predicates = {
            "gold": gold_pred,
            "gold_shade": lambda r, g, b: 175 <= r <= 225 and 115 <= g <= 165
            and b <= 90 and r - g >= 35 and g - b >= 60,
            "warm": lambda r, g, b: min(r, g, b) >= 225 and r >= g >= b,
            "warm_shade": lambda r, g, b: 195 <= r <= 225 and 185 <= g <= 215
            and 170 <= b <= 200 and r >= g >= b and r - b >= 15,
            "outline": lambda r, g, b: max(r, g, b) <= 45,
        }
        interior_probes = {
            "password_icon": (
                (29, 41, "gold"),
                (51, 27, "gold"),
                (52, 30, "gold_shade"),
                (24, 45, "outline"),
            ),
            "password_add_icon": (
                (44, 52, "warm"),
                (53, 52, "outline"),
                (47, 52, "outline"),
                (53, 47, "outline"),
                (17, 36, "gold"),
                (28, 35, "gold"),
                (45, 25, "gold_shade"),
            ),
            "password_input_icon": (
                (38, 20, "warm"),
                (23, 21, "warm"),
                (25, 46, "gold"),
                (16, 26, "outline"),
                (33, 26, "outline"),
                (20, 55, "warm_shade"),
            ),
            "password_delete_icon": (
                (35, 14, "gold"),
                (38, 24, "gold"),
                (38, 48, "gold"),
                (26, 47, "warm"),
                (38, 61, "warm"),
                (35, 9, "outline"),
            ),
        }
        for probe_x, probe_y, probe_palette in interior_probes[symbol]:
            probe_index = probe_y * 76 + probe_x
            if alpha[probe_index] != 255:
                errors.append(
                    f"{symbol}.c: filled glyph interior probe ({probe_x}, {probe_y}) is not opaque"
                )
                continue
            packed = (
                color_plane[2 * probe_index]
                | (color_plane[2 * probe_index + 1] << 8)
            )
            r5 = (packed >> 11) & 0x1F
            g6 = (packed >> 5) & 0x3F
            b5 = packed & 0x1F
            red = (r5 << 3) | (r5 >> 2)
            green = (g6 << 2) | (g6 >> 4)
            blue = (b5 << 3) | (b5 >> 2)
            if not probe_predicates[probe_palette](red, green, blue):
                errors.append(
                    f"{symbol}.c: glyph is not filled {probe_palette} at interior probe "
                    f"({probe_x}, {probe_y}): RGB ({red}, {green}, {blue})"
                )

        # All four icons must share one flat matte midnight-navy tile: the same
        # exact RGB565 value at multiple glyph-free tile samples.
        sample_points = [(15, 3), (30, 3), (38, 3), (50, 3), (60, 3), (3, 38), (72, 38)]
        for sample_x, sample_y in sample_points:
            sample_index = sample_y * 76 + sample_x
            if alpha[sample_index] != 255:
                errors.append(
                    f"{symbol}.c: flat tile sample ({sample_x}, {sample_y}) is not opaque"
                )
                continue
            packed = (
                color_plane[2 * sample_index]
                | (color_plane[2 * sample_index + 1] << 8)
            )
            if packed != unified_tile_packed:
                actual = (
                    (packed >> 11) & 0x1F,
                    (packed >> 5) & 0x3F,
                    packed & 0x1F,
                )
                r5, g6, b5 = actual
                actual_rgb = (
                    (r5 << 3) | (r5 >> 2),
                    (g6 << 2) | (g6 >> 4),
                    (b5 << 3) | (b5 >> 2),
                )
                errors.append(
                    f"{symbol}.c: tile sample ({sample_x}, {sample_y}) is "
                    f"0x{packed:04x} {actual_rgb}, expected shared neutral tile "
                    f"0x{unified_tile_packed:04x} {unified_tile_rgb}"
                )
                break

    for filename, (expected_cf, expected_w, expected_h, expected_bytes) in sorted(
        _EXPECTED_ICON_FORMATS.items()
    ):
        icon_path = icons_dir / filename
        if not icon_path.is_file():
            errors.append(f"icons: missing icons/{filename}")
            continue
        code = strip_c(icon_path.read_text(encoding="utf-8"))
        match = re.search(
            r"const\s+lv_image_dsc_t\s+(\w+)\s*=\s*\{(.*?)\};", code, re.S
        )
        if match is None:
            errors.append(f"{filename}: missing image descriptor")
            continue
        descriptor = match.group(2)
        for pattern, description in (
            (r"\.header\.cf\s*=\s*" + expected_cf, f"format {expected_cf}"),
            (r"\.header\.magic\s*=\s*LV_IMAGE_HEADER_MAGIC", "image header magic"),
            (r"\.header\.w\s*=\s*" + str(expected_w), f"width {expected_w}"),
            (r"\.header\.h\s*=\s*" + str(expected_h), f"height {expected_h}"),
        ):
            if not re.search(pattern, descriptor):
                errors.append(f"{filename}: missing {description}")
                break
        size_match = re.search(r"\.data_size\s*=\s*([0-9\s\*]+)\s*,", descriptor)
        if size_match is None:
            errors.append(f"{filename}: missing data_size")
        else:
            data_size = 1
            for factor in size_match.group(1).split("*"):
                data_size *= int(factor.strip())
            if data_size != expected_bytes:
                errors.append(
                    f"{filename}: data_size {data_size} != expected {expected_bytes}"
                )
    for symbol, filename, w, h, min_pixels in (
        ("bluetooth_target", "bluetooth_target.c", 76, 76, 600),
        ("bluetooth_on", "bluetooth_on.c", 45, 45, 300),
        ("plug_on", "plug_on.c", 45, 45, 200),
    ):
        _check_a8_icon(errors, icons_dir, symbol, filename, w, h, min_pixels)

    symbols = [symbol for _, symbol in _PASSWORD_ICON_ITEMS]
    if len(alpha_planes) == len(symbols):
        reference_alpha = alpha_planes[symbols[0]]
        for symbol in symbols[1:]:
            if alpha_planes[symbol] != reference_alpha:
                errors.append(
                    f"password icons: {symbol} must share the rounded-tile alpha footprint"
                )
        def _decode_plane_pixel(plane, pixel_index):
            packed = plane[2 * pixel_index] | (plane[2 * pixel_index + 1] << 8)
            r5 = (packed >> 11) & 0x1F
            g6 = (packed >> 5) & 0x3F
            b5 = packed & 0x1F
            return (
                (r5 << 3) | (r5 >> 2),
                (g6 << 2) | (g6 >> 4),
                (b5 << 3) | (b5 >> 2),
            )

        def _glyph_mask(symbol):
            plane = color_planes[symbol]
            alpha = alpha_planes[symbol]
            mask = set()
            for pixel_index, alpha_value in enumerate(alpha):
                if alpha_value == 0:
                    continue
                red, green, blue = _decode_plane_pixel(plane, pixel_index)
                if max(
                    abs(red - unified_tile_rgb[0]),
                    abs(green - unified_tile_rgb[1]),
                    abs(blue - unified_tile_rgb[2]),
                ) > 18:
                    mask.add(pixel_index)
            return mask

        glyph_masks = {symbol: _glyph_mask(symbol) for symbol in symbols}
        for symbol, mask in glyph_masks.items():
            if len(mask) < 500:
                errors.append(
                    f"{symbol}.c: glyph mask too small ({len(mask)} pixels)"
                )
                continue
            xs = [pixel_index % 76 for pixel_index in mask]
            ys = [pixel_index // 76 for pixel_index in mask]
            if min(xs) < 1 or max(xs) > 74 or min(ys) < 1 or max(ys) > 74:
                errors.append(
                    f"{symbol}.c: glyph mask leaves the rounded tile "
                    f"({min(xs)}, {min(ys)}, {max(xs)}, {max(ys)})"
                )
        for index, first in enumerate(symbols):
            for second in symbols[index + 1 :]:
                first_mask = glyph_masks[first]
                second_mask = glyph_masks[second]
                union = first_mask | second_mask
                if not union:
                    continue
                difference = len(first_mask ^ second_mask) / len(union)
                if difference < 0.20:
                    errors.append(
                        f"password icons: {first} and {second} glyph masks are too similar "
                        f"({difference:.2f} symmetric-difference fraction)"
                    )
        key_mask = glyph_masks["password_icon"]
        add_mask = glyph_masks["password_add_icon"]
        add_union = key_mask | add_mask
        add_difference = (
            len(key_mask ^ add_mask) / len(add_union) if add_union else 0.0
        )
        if add_difference < 0.50 or len(key_mask ^ add_mask) < 400:
            errors.append(
                "password_add_icon.c: key+plus glyph mask must clearly differ from "
                f"the plain Passwords key ({add_difference:.2f}, "
                f"{len(key_mask ^ add_mask)} pixels)"
            )
        add_plane = color_planes["password_add_icon"]
        add_alpha = alpha_planes["password_add_icon"]
        add_warm_points = []
        add_gold_points = []
        for pixel_index, alpha_value in enumerate(add_alpha):
            if alpha_value == 0:
                continue
            red, green, blue = _decode_plane_pixel(add_plane, pixel_index)
            point = (pixel_index % 76, pixel_index // 76)
            if min(red, green, blue) >= 200 and red >= green >= blue:
                add_warm_points.append(point)
            if (
                red >= 170 and green >= 110 and red - green >= 15
                and green - blue >= 35 and blue <= 170
            ):
                add_gold_points.append(point)
        warm_cx = warm_cy = None
        if len(add_warm_points) < 180 or len(add_warm_points) > 500:
            errors.append(
                "password_add_icon.c: circular plus badge warm-white coverage out of "
                f"range ({len(add_warm_points)} pixels)"
            )
        if not add_warm_points or any(
            x <= 38 or y <= 38 for x, y in add_warm_points
        ):
            errors.append(
                "password_add_icon.c: plus badge must sit in the lower-right corner"
            )
        else:
            warm_xs = [x for x, _y in add_warm_points]
            warm_ys = [y for _x, y in add_warm_points]
            if max(warm_xs) - min(warm_xs) > 25 or max(warm_ys) - min(warm_ys) > 25:
                errors.append(
                    "password_add_icon.c: plus badge must be a small circular badge"
                )
            warm_cx = sum(warm_xs) / len(warm_xs)
            warm_cy = sum(warm_ys) / len(warm_ys)
        center_rgb = _decode_plane_pixel(add_plane, 38 * 76 + 38)
        if max(
            abs(center_rgb[0] - unified_tile_rgb[0]),
            abs(center_rgb[1] - unified_tile_rgb[1]),
            abs(center_rgb[2] - unified_tile_rgb[2]),
        ) > 14:
            errors.append(
                "password_add_icon.c: centered glyph must not form a medical-style "
                f"cross (center RGB {center_rgb})"
            )
        badge_center = _decode_plane_pixel(add_plane, 52 * 76 + 53)
        if max(badge_center) > 45:
            errors.append(
                "password_add_icon.c: plus badge must carry a dark-navy plus"
            )
        badge_ring = _decode_plane_pixel(add_plane, 52 * 76 + 44)
        if not (
            min(badge_ring) >= 200
            and badge_ring[0] >= badge_ring[1] >= badge_ring[2]
        ):
            errors.append(
                "password_add_icon.c: plus badge must carry a warm-white disc"
            )
        if len(add_gold_points) < 150:
            errors.append(
                "password_add_icon.c: missing golden key beside the plus badge "
                f"({len(add_gold_points)} gold pixels)"
            )
        else:
            gold_xs = [x for x, _y in add_gold_points]
            gold_ys = [y for _x, y in add_gold_points]
            gold_cx = sum(gold_xs) / len(gold_xs)
            gold_cy = sum(gold_ys) / len(gold_ys)
            if warm_cx is not None and (
                gold_cx > warm_cx - 10 or gold_cy > warm_cy - 10
            ):
                errors.append(
                    "password_add_icon.c: golden key must lead the composition "
                    "above-left of the plus badge"
                )


def check_fido_ui_invariants(root, errors):
    display_dir = root / "components" / "display"
    fido_h_path = display_dir / "include" / "fido_ui.h"
    fido_layout_path = display_dir / "include" / "fido_layout.h"
    fido_c_path = display_dir / "fido_ui.c"
    fido_gui_path = display_dir / "keyboard_gui_fido.c"
    menu_path = display_dir / "menu_state_machine.c"
    gui_path = display_dir / "keyboard_gui.c"
    cmake_path = display_dir / "CMakeLists.txt"
    makefile_path = root / "tests" / "Makefile"
    test_path = root / "tests" / "test_fido_ui.c"
    for label, path in (
        ("fido_ui.h", fido_h_path),
        ("fido_layout.h", fido_layout_path),
        ("fido_ui.c", fido_c_path),
        ("keyboard_gui_fido.c", fido_gui_path),
        ("menu_state_machine.c", menu_path),
        ("keyboard_gui.c", gui_path),
        ("display/CMakeLists.txt", cmake_path),
        ("tests/Makefile", makefile_path),
        ("test_fido_ui.c", test_path),
    ):
        if not path.is_file():
            errors.append(f"FIDO UI: missing {label}")
            return

    fido_h_raw = fido_h_path.read_text(encoding="utf-8")
    fido_h = strip_c(fido_h_raw)
    fido_c = strip_c(fido_c_path.read_text(encoding="utf-8"))
    fido_gui_raw = fido_gui_path.read_text(encoding="utf-8")
    fido_gui = strip_c(fido_gui_raw)
    layout = strip_c(fido_layout_path.read_text(encoding="utf-8"))
    layout_raw = fido_layout_path.read_text(encoding="utf-8")
    menu_raw = menu_path.read_text(encoding="utf-8")
    menu = strip_c(menu_raw)
    gui = strip_c(gui_path.read_text(encoding="utf-8"))
    cmake = cmake_path.read_text(encoding="utf-8")
    makefile = makefile_path.read_text(encoding="utf-8")

    # Public backend/prompt contract.
    for symbol in (
        "fido_ui_status_t",
        "fido_ui_backend_ops_t",
        "fido_ui_register_backend",
        "fido_ui_get_status",
        "fido_ui_pin_settings_available",
        "fido_ui_set_enabled",
        "fido_ui_reset_credentials",
        "fido_ui_prompt_request",
        "fido_ui_prompt_is_active",
        "fido_ui_prompt_handle_input",
        "fido_ui_prompt_report_outcome",
        "fido_ui_poll",
        "fido_ui_format_app_identity",
    ):
        if not re.search(r"\b" + symbol + r"\b", fido_h):
            errors.append(f"fido_ui.h: missing public contract symbol {symbol}")
    for op in ("get_status", "set_enabled", "reset_credentials"):
        if not re.search(r"\(\s*\*\s*" + op + r"\s*\)\s*\(", fido_h):
            errors.append(f"fido_ui.h: backend ops must include {op} callback")
    if "fido_ui_status_t" not in fido_h or "available" not in fido_h:
        errors.append("fido_ui.h: status contract must expose availability")

    # Never expose private key/handle/attestation/PIN material in the UI API
    # or implementation.
    forbidden_material = (
        "private_key", "priv_key", "att_key", "att_cert", "key_handle",
        "wrapped_key", "master_key", "secret_key", "plaintext",
        "pin_code", "pin_entry", "pin_input", "pin_buffer", "pin_value",
    )
    for label, text in (
        ("fido_ui.h", fido_h),
        ("fido_ui.c", fido_c),
        ("keyboard_gui_fido.c", fido_gui),
    ):
        for token in forbidden_material:
            if re.search(r"\b" + token + r"\b", text):
                errors.append(
                    f"{label}: forbidden key/handle/PIN material symbol {token}"
                )
    if re.search(r"\blv_textarea\w*\s*\(", fido_gui):
        errors.append(
            "keyboard_gui_fido.c: must not create a PIN/text input textarea (no host/local PIN entry)"
        )
    for forbidden_api in ("send_string", "keyboard_report"):
        if re.search(r"\b" + forbidden_api + r"\b", fido_gui):
            errors.append(
                f"keyboard_gui_fido.c: FIDO UI must not type/export data via {forbidden_api}"
            )

    # Timing constants and layout asserts.
    if not re.search(r"#define\s+FIDO_UI_PROMPT_TIMEOUT_MS\s+30000u?\b", fido_h):
        errors.append("fido_ui.h: prompt timeout must be 30000 ms")
    if not re.search(
            r"#define\s+FIDO_UI_RESET_CONFIRM_TIMEOUT_MS\s+10000u?\b", fido_h):
        errors.append("fido_ui.h: reset confirmation timeout must be 10000 ms")
    if not re.search(r"#define\s+FIDO_UI_APP_HASH_SIZE\s+32u?\b", fido_h):
        errors.append("fido_ui.h: app hash input must be 32 bytes")
    if not re.search(
            r"#define\s+FIDO_UI_APP_HASH_DISPLAY_BYTES\s+8u?\b", fido_h):
        errors.append("fido_ui.h: app identity display must use only 8 bytes")
    if layout.count("_Static_assert") < 10:
        errors.append("fido_layout.h: missing layout static asserts")
    for macro in (
        "FIDO_PROMPT_CARD_BORDER_PX", "FIDO_PROMPT_PAD_PX",
        "FIDO_PROMPT_WIDTH_PX", "FIDO_PROMPT_HEIGHT_PX",
        "FIDO_PROMPT_HEADER_HEIGHT_PX", "FIDO_PROMPT_CONTENT_HEIGHT_PX",
        "FIDO_PROMPT_LINES_HEIGHT_PX",
    ):
        if macro not in layout_raw:
            errors.append(f"fido_layout.h: missing prompt inner-box metric {macro}")
    if not re.search(
            r"FIDO_PROMPT_WIDTH_PX\s*==\s*LCD_WIDTH\s*-\s*2u\s*\*\s*"
            r"\(FIDO_PROMPT_CARD_BORDER_PX\s*\+\s*FIDO_PROMPT_PAD_PX\)",
            layout_raw, re.S):
        errors.append(
            "fido_layout.h: prompt width must subtract its border and padding"
        )
    if not re.search(
            r"FIDO_PROMPT_HEIGHT_PX\s*==\s*LCD_HEIGHT\s*-\s*2u\s*\*\s*"
            r"\(FIDO_PROMPT_CARD_BORDER_PX\s*\+\s*FIDO_PROMPT_PAD_PX\)",
            layout_raw, re.S):
        errors.append(
            "fido_layout.h: prompt height must subtract its border and padding"
        )
    if not re.search(r"#define\s+FIDO_CONTENT_HEIGHT_PX\s+PW_CONTENT_HEIGHT_PX\b",
                     layout_raw) or \
            not re.search(r"FIDO_CONTENT_HEIGHT_PX\s*==\s*59u", layout_raw):
        errors.append("fido_layout.h: content height must remain 59 px")
    if not re.search(r"#define\s+FIDO_HEADER_HEIGHT_PX\s+PW_HEADER_HEIGHT_PX\b",
                     layout_raw) or \
            not re.search(r"FIDO_HEADER_HEIGHT_PX\s*>=", layout_raw):
        errors.append("fido_layout.h: header height must remain 15 px")
    if "LCD_HEIGHT" not in layout_raw:
        errors.append("fido_layout.h: layout must reference LCD_HEIGHT")
    if "fido_layout.h" not in fido_gui_raw:
        errors.append("keyboard_gui_fido.c: must include fido_layout.h metrics")
    if len(re.findall(
            r"lv_obj_set_size\s*\(\s*[^,]+,\s*LCD_WIDTH\s*,\s*LCD_HEIGHT\s*\)",
            fido_gui)) < 2:
        errors.append(
            "keyboard_gui_fido.c: screen and prompt overlay must be 284x76"
        )

    # Format only the first 8 hash bytes (never the full 32-byte hash).
    fmt_body = _c_function_body(fido_c, "fido_ui_format_app_identity")
    if fmt_body is None:
        errors.append("fido_ui.c: missing fido_ui_format_app_identity")
    else:
        if "FIDO_UI_APP_HASH_DISPLAY_BYTES" not in fmt_body:
            errors.append(
                "fido_ui.c: app identity formatter must bound to 8 display bytes"
            )
        if "FIDO_UI_APP_HASH_SIZE" in fmt_body:
            errors.append(
                "fido_ui.c: app identity formatter must not iterate the full 32-byte hash"
            )

    # Backend calls must be guarded by registration checks.
    for func_name, op in (
        ("fido_ui_set_enabled", "s_backend_ops.set_enabled"),
        ("fido_ui_reset_credentials", "s_backend_ops.reset_credentials"),
    ):
        body = _c_function_body(fido_c, func_name)
        if body is None:
            errors.append(f"fido_ui.c: missing {func_name}")
            continue
        guard = re.search(r"!\s*s_backend_registered\s*\|\|\s*!\s*" +
                          re.escape(op), body)
        atomic_guard = (
            "__atomic_load_n(&s_backend_registered" in body and
            re.search(r"\|\|\s*!\s*" + re.escape(op), body) is not None
        )
        if (guard is None and not atomic_guard) or body.find(op) < 0:
            errors.append(
                f"fido_ui.c: {func_name} must check backend registration before calling {op}"
            )
    pin_body = _c_function_body(fido_c, "fido_ui_pin_settings_available")
    if pin_body is None:
        errors.append("fido_ui.c: missing fido_ui_pin_settings_available")
    else:
        if not ("ctap2_supported" in pin_body and
                "pin_supported" in pin_body and
                re.search(r"ctap2_supported\s*&&\s*(?:status\.)?pin_supported",
                          pin_body)):
            errors.append(
                "fido_ui.c: PIN Settings availability must require CTAP2 + clientPIN capability"
            )

    # Security Key menu wiring and existing order preservation.
    creates = dict(re.findall(
        r'struct\s+menu_item\s*\*\s*(\w+)\s*=\s*menu_item_create\s*\(\s*"([^"]+)"',
        menu_raw,
    ))
    if not re.search(
            r'menu_item_create\(\s*"Security Key"\s*,\s*&keyboard_lock_icon\s*,',
            menu_raw):
        errors.append(
            "menu_state_machine.c: top-level Security Key must reuse keyboard_lock_icon"
        )
    root_adds = re.findall(
        r"menu_item_add_child\s*\(\s*s_menu_context\.root_menu\s*,\s*(\w+)\s*\)",
        menu,
    )
    root_items = [creates.get(var) for var in root_adds]
    expected_root = [
        "Keyboard Mode", "Bluetooth", "WiFi", "LED", "Games", "Passwords",
        "About", "Security Key",
    ]
    if root_items != expected_root:
        errors.append(
            "menu_state_machine.c: main menu order must preserve existing items "
            f"and append Security Key last (found {root_items})"
        )
    security_adds = re.findall(
        r"menu_item_add_child\s*\(\s*security_menu\s*,\s*(\w+)\s*\)", menu
    )
    security_items = [creates.get(var) for var in security_adds]
    expected_security = [
        "Status", "Enable / Disable", "Reset Credentials", "PIN Settings",
    ]
    if security_items != expected_security:
        errors.append(
            "menu_state_machine.c: Security Key submenu must contain Status, "
            "Enable / Disable, Reset Credentials and conditional PIN Settings "
            f"in order (found {security_items})"
        )
    setup_body = _c_function_body(menu, "menu_setup_tree")
    if setup_body is None:
        errors.append("menu_state_machine.c: missing menu_setup_tree")
    else:
        pin_blocks = [
            block for block in _find_if_blocks(setup_body)
            if _norm_c_condition(block["cond"]) ==
            "fido_ui_pin_settings_available()"
        ]
        if len(pin_blocks) != 1:
            errors.append(
                "menu_state_machine.c: PIN Settings must be gated by exactly one "
                "fido_ui_pin_settings_available() check"
            )
        else:
            pin_body_setup = pin_blocks[0]["then_body"]
            if ("menu_item_add_child" not in pin_body_setup or
                    "fido_pin" not in pin_body_setup or
                    "menu_item_create" not in pin_body_setup):
                errors.append(
                    "menu_state_machine.c: PIN Settings create/add must stay inside "
                    "the capability guard"
                )
        pin_raw_guard = re.search(
            r"if\s*\(\s*fido_ui_pin_settings_available\s*\(\s*\)\s*\)\s*\{"
            r"[^}]*PIN Settings[^}]*menu_item_add_child\s*\(\s*security_menu\s*,",
            menu_raw,
            re.S,
        )
        if pin_raw_guard is None:
            errors.append(
                "menu_state_machine.c: PIN Settings item must not be created unconditionally"
            )
    if not re.search(
            r'menu_item_create\(\s*"PIN Settings"[^;]*keyboard_gui_fido_prepare_pin'
            r'\s*,\s*keyboard_gui_fido_post_pin\s*,\s*NULL\s*,\s*NULL\s*\)',
            menu_raw):
        errors.append(
            "menu_state_machine.c: PIN Settings must have no input/action handler "
            "(no host PIN path)"
        )
    if "PIN Settings" in menu_raw and \
            '"Enter PIN on computer"' not in fido_gui_raw:
        errors.append(
            "keyboard_gui_fido.c: PIN Settings screen must show explicit computer PIN guidance"
        )

    # Input gate / prompt routing before menu navigation and timeout handling.
    accept_body = _c_function_body(menu, "menu_state_accept_keys")
    if accept_body is None or "fido_ui_prompt_is_active" not in accept_body:
        errors.append(
            "menu_state_machine.c: menu_state_accept_keys must capture keys while a FIDO prompt is active"
        )
    event_body = _c_function_body(menu, "menu_state_process_event")
    if event_body is None:
        errors.append("menu_state_machine.c: missing menu_state_process_event")
    else:
        prompt_pos = event_body.find("fido_ui_prompt_is_active")
        handle_pos = event_body.find("fido_ui_prompt_handle_input")
        target_pos = event_body.find("if (!s_menu_context.current_menu)")
        switch_pos = event_body.find("switch (event)")
        enter_pos = event_body.find("case INPUT_EVENT_ENTER:")
        if (min(prompt_pos, handle_pos, target_pos, switch_pos, enter_pos) < 0 or
                not (prompt_pos < handle_pos < target_pos < switch_pos)):
            errors.append(
                "menu_state_machine.c: FIDO prompt input must consume events before "
                "menu navigation or Enter feedback"
            )
        if "fido_ui_prompt_handle_input" in event_body and handle_pos > enter_pos:
            errors.append(
                "menu_state_machine.c: prompt input routing must precede menu Enter case"
            )
    input_body = _c_function_body(gui, "keyboard_gui_handle_key_input")
    if input_body is None or "menu_state_accept_keys" not in input_body:
        errors.append(
            "keyboard_gui.c: handle_key_input must gate host typing through menu_state_accept_keys"
        )
    else:
        if not re.search(r"if\s*\(\s*accept_keys\s*\)\s*\{\s*return\s+true\s*;",
                         input_body) or "return false" not in input_body:
            errors.append(
                "keyboard_gui.c: accepted GUI keys must consume reports (host output blocked)"
            )

    # Prompt preparation: release keys, suspend menu timeout, then show modal.
    show_body = _c_function_body(fido_gui, "fido_prompt_show_pending")
    if show_body is None:
        errors.append("keyboard_gui_fido.c: missing fido_prompt_show_pending")
    else:
        release_pos = show_body.find("keyboard_gui_release_held_keys")
        suspend_pos = show_body.find("menu_state_suspend_timeout")
        active_pos = show_body.find("__atomic_store_n(&s_prompt_active, true")
        if min(release_pos, suspend_pos, active_pos) < 0 or not (
                release_pos < suspend_pos < active_pos):
            errors.append(
                "keyboard_gui_fido.c: prompt must release held keys and suspend the "
                "5 s menu timeout before becoming active"
            )
        if "keyboard_gui_passwords_is_typing" not in show_body:
            errors.append(
                "keyboard_gui_fido.c: prompt must serialize with active password typing"
            )
        pending_clear_pos = show_body.find("memset(&s_pending")
        reserved_release_pos = show_body.find("fido_prompt_release_claim(seq)")
        if pending_clear_pos < 0 or reserved_release_pos < 0 or \
                not (pending_clear_pos < reserved_release_pos):
            errors.append(
                "keyboard_gui_fido.c: prompt show/reject must clear pending request "
                "before releasing its generation claim"
            )
        if show_body.rfind("memset(&s_pending") != pending_clear_pos:
            errors.append(
                "keyboard_gui_fido.c: prompt show/reject must not wipe pending state "
                "after a reentrant callback may have enqueued a new request"
            )
        for marker in ("fido_prompt_claim_seq(claim) != seq",
                       "FIDO_PROMPT_CLAIM_READY",
                       "fido_prompt_consume_cancel_target(seq)"):
            if marker not in show_body:
                errors.append(
                    f"keyboard_gui_fido.c: prompt show must enforce generation/token ({marker})"
                )
    finish_body = _c_function_body(fido_gui, "fido_prompt_finish")
    if finish_body is None:
        errors.append("keyboard_gui_fido.c: missing fido_prompt_finish")
    else:
        if "menu_state_resume_timeout" not in finish_body:
            errors.append(
                "keyboard_gui_fido.c: prompt end must resume the 5 s menu timeout"
            )
        callback_pos = finish_body.find(
            "req.callback(req.action, result, req.ctx)")
        pending_clear_pos = finish_body.find("memset(&s_pending")
        reserved_release_pos = finish_body.find("fido_prompt_release_claim(seq)")
        if callback_pos < 0:
            errors.append(
                "keyboard_gui_fido.c: prompt end must invoke the callback once"
            )
        if min(pending_clear_pos, reserved_release_pos, callback_pos) < 0 or not (
                pending_clear_pos < reserved_release_pos < callback_pos):
            errors.append(
                "keyboard_gui_fido.c: prompt finish must clear pending state before "
                "releasing the generation claim and invoking the callback"
            )
        if finish_body.rfind("memset(&s_pending") > callback_pos:
            errors.append(
                "keyboard_gui_fido.c: prompt finish must not wipe pending state after "
                "a reentrant callback may have enqueued a new request"
            )
    handle_body = _c_function_body(fido_gui, "fido_ui_prompt_handle_input")
    if handle_body is None:
        errors.append("keyboard_gui_fido.c: missing fido_ui_prompt_handle_input")
    else:
        for marker in (
            "INPUT_EVENT_ENTER", "FIDO_UI_PROMPT_CONFIRMED",
            "INPUT_EVENT_ESC", "INPUT_EVENT_BACKSPACE",
            "FIDO_UI_PROMPT_CANCELLED",
        ):
            if marker not in handle_body:
                errors.append(
                    f"keyboard_gui_fido.c: prompt input must handle {marker}"
                )
        if "menu_navigate_to" in handle_body or "menu_state_process_event" in handle_body:
            errors.append(
                "keyboard_gui_fido.c: prompt input must not navigate the underlying menu"
            )
    request_body = _c_function_body(fido_gui, "fido_ui_prompt_request")
    if request_body is None:
        errors.append("keyboard_gui_fido.c: missing fido_ui_prompt_request")
    else:
        if "fido_ui_backend_registered" not in request_body or \
                "fido_ui_get_status" not in request_body or \
                "status.enabled" not in request_body:
            errors.append(
                "keyboard_gui_fido.c: prompt request must reject unavailable/disabled backend"
            )
        if "fido_prompt_try_reserve" not in request_body or \
                "drv_loop_post_event" not in request_body:
            errors.append(
                "keyboard_gui_fido.c: prompt request must serialize via generation "
                "claim and route via drv_loop"
            )
        if "lv_" in request_body:
            errors.append(
                "keyboard_gui_fido.c: prompt request must not touch LVGL outside GUI context"
            )
        if "__atomic_load_n(&s_gui_ready" not in request_body or \
                "fido_prompt_try_reserve" not in request_body or \
                "fido_prompt_publish_ready(seq)" not in request_body or \
                "sizeof(token)" not in request_body:
            errors.append(
                "keyboard_gui_fido.c: prompt request must use atomic generation claim, "
                "payload publish and token-tagged event"
            )
        populate_pos = request_body.find("s_pending.action = action")
        publish_pos = request_body.find("fido_prompt_publish_ready(seq)")
        post_pos = request_body.find("drv_loop_post_event")
        hook_pos = request_body.find("fido_ui_test_prompt_reserved_hook(seq)")
        if min(populate_pos, publish_pos, post_pos) < 0 or not (
                populate_pos < publish_pos < post_pos):
            errors.append(
                "keyboard_gui_fido.c: pending payload must be populated before READY "
                "publish, and request event posted only after publish"
            )
        if hook_pos < 0 or not (hook_pos < populate_pos):
            errors.append(
                "keyboard_gui_fido.c: reservation test hook must run after claim before "
                "pending payload/publish"
            )
        if "#ifdef FIDO_UI_TEST_HOOKS" not in request_body:
            errors.append(
                "keyboard_gui_fido.c: reservation test hook must be compile-time guarded"
            )
    active_body = _c_function_definition_body(
        fido_gui, "fido_ui_prompt_is_active")
    if active_body is None or \
            "__atomic_load_n(&s_prompt_active" not in active_body:
        errors.append(
            "keyboard_gui_fido.c: prompt active check must use atomic load"
        )
    pending_feedback_body = _c_function_body(
        fido_gui, "fido_ui_prompt_dismiss_feedback_pending")
    if pending_feedback_body is None or \
            "__atomic_load_n(&s_prompt_active" not in pending_feedback_body or \
            "__atomic_load_n(&s_prompt_feedback_active" not in pending_feedback_body:
        errors.append(
            "keyboard_gui_fido.c: banner pending check must use atomic loads"
        )
    init_body = _c_function_body(fido_gui, "keyboard_gui_fido_init")
    if init_body is None or \
            "__atomic_store_n(&s_gui_ready" not in init_body:
        errors.append(
            "keyboard_gui_fido.c: GUI-ready flag must use atomic store"
        )
    internal_h_path = (display_dir / "private_include" /
                       "keyboard_gui_internal.h")
    internal_h_raw = (internal_h_path.read_text(encoding="utf-8")
                      if internal_h_path.is_file() else "")
    if not internal_h_raw:
        errors.append("FIDO UI: missing private_include/keyboard_gui_internal.h")
    else:
        reset_decl_doc = internal_h_raw.split("keyboard_gui_fido_reset", 1)[0]
        reset_decl_doc = reset_decl_doc[max(0, len(reset_decl_doc) - 900):]
        for marker in (
            "GUI/idle-context only", "fido_ui_prompt_request()",
            "reservation", "GUI loop",
        ):
            if marker.lower() not in reset_decl_doc.lower():
                errors.append(
                    "keyboard_gui_internal.h: keyboard_gui_fido_reset doc must "
                    f"state caller-context contract ({marker})"
                )
    reset_doc = fido_gui_raw.split("void keyboard_gui_fido_reset(void)", 1)[0]
    reset_doc = reset_doc[max(0, len(reset_doc) - 900):]
    for marker in (
        "GUI/init/test-teardown reset only", "without holding",
        "fido_ui_prompt_request()", "reservation",
    ):
        if marker.lower() not in reset_doc.lower():
            errors.append(
                "keyboard_gui_fido.c: keyboard_gui_fido_reset implementation doc "
                f"must state reservation/caller-context contract ({marker})"
            )
    for source_root in (root / "components", root / "main"):
        if not source_root.is_dir():
            continue
        for source_path in source_root.rglob("*.c"):
            if source_path == fido_gui_path:
                continue
            source_code = strip_c(source_path.read_text(encoding="utf-8"))
            if re.search(r"\bkeyboard_gui_fido_reset\s*\(", source_code):
                errors.append(
                    "production code must not call keyboard_gui_fido_reset() "
                    f"({source_path.relative_to(root)}); it is GUI/idle/test "
                    "teardown only unless serialized onto the GUI loop"
                )
    reset_body = _c_function_body(fido_gui, "keyboard_gui_fido_reset")
    if reset_body is None:
        errors.append("keyboard_gui_fido.c: missing keyboard_gui_fido_reset")
    else:
        destroy_pos = reset_body.find("fido_screen_destroy_active()")
        callback_pos = reset_body.find(
            "req.callback(req.action, FIDO_UI_PROMPT_CANCELLED, req.ctx)")
        if destroy_pos < 0 or callback_pos < 0 or \
                not (destroy_pos < callback_pos):
            errors.append(
                "keyboard_gui_fido.c: reset cleanup must delete the active screen "
                "and deliver CANCELLED once for any pending/active request"
            )
        if "if (have_req && req.callback)" not in reset_body:
            errors.append(
                "keyboard_gui_fido.c: reset cleanup must guard the pending callback "
                "with have_req && req.callback (not a disabled condition)"
            )
        if "fido_prompt_release_claim(0u)" not in reset_body or \
                "s_cancel_target_seq" not in reset_body:
            errors.append(
                "keyboard_gui_fido.c: reset cleanup must release the generation claim "
                "and clear the cancel target atomically"
            )
    poll_body = _c_function_body(fido_gui, "fido_ui_poll")
    if poll_body is None:
        errors.append("keyboard_gui_fido.c: missing fido_ui_poll")
    else:
        if "FIDO_UI_PROMPT_TIMEOUT_MS" not in poll_body or not re.search(
                r"elapsed_ms\s*>=\s*\(int64_t\)\s*FIDO_UI_PROMPT_TIMEOUT_MS",
                poll_body):
            errors.append(
                "keyboard_gui_fido.c: prompt must time out at the 30 s constant"
            )
        if "fido_reset_screen_tick" not in poll_body:
            errors.append(
                "keyboard_gui_fido.c: poll must drive reset-confirmation timeout"
            )
    reset_tick_body = _c_function_body(fido_gui, "fido_reset_screen_tick")
    if reset_tick_body is None:
        errors.append("keyboard_gui_fido.c: missing fido_reset_screen_tick")
    else:
        if "FIDO_UI_RESET_CONFIRM_TIMEOUT_MS" not in reset_tick_body or not re.search(
                r">=\s*FIDO_UI_RESET_CONFIRM_TIMEOUT_MS", reset_tick_body):
            errors.append(
                "keyboard_gui_fido.c: reset confirmation must time out at the 10 s constant"
            )
        if "fido_ui_reset_credentials" in reset_tick_body:
            errors.append(
                "keyboard_gui_fido.c: reset timeout must never call the backend reset"
            )
    outcome_body = _c_function_body(fido_gui, "fido_ui_prompt_report_outcome")
    if outcome_body is None or "lv_" in outcome_body:
        errors.append(
            "keyboard_gui_fido.c: outcome reporting must be LVGL-free (GUI-safe via poll)"
        )

    # Reset only after explicit Enter confirmation; unavailable never calls backend.
    reset_calls = list(_call_matches(fido_gui, "fido_ui_reset_credentials"))
    if len(reset_calls) != 1:
        errors.append(
            "keyboard_gui_fido.c: reset backend call must appear exactly once "
            f"(found {len(reset_calls)})"
        )
    reset_action_body = _c_function_body(fido_gui, "fido_reset_action")
    if reset_action_body is None:
        errors.append("keyboard_gui_fido.c: missing fido_reset_action")
    else:
        guard_pos = reset_action_body.find("gui->reset_state != FIDO_RESET_CONFIRM")
        call_pos = reset_action_body.find("fido_ui_reset_credentials")
        running_pos = reset_action_body.find("FIDO_RESET_RUNNING")
        if guard_pos < 0 or call_pos < 0 or running_pos < 0 or \
                not (guard_pos < running_pos < call_pos):
            errors.append(
                "keyboard_gui_fido.c: reset must guard CONFIRM state before calling "
                "backend and transition RUNNING to block repeated Enter"
            )
        if "fido_ui_backend_registered" not in reset_action_body or \
                "gui->status_ok" not in reset_action_body:
            errors.append(
                "keyboard_gui_fido.c: reset action must refuse unavailable/unknown backend"
            )
    reset_timeout_body = _c_function_body(fido_gui, "fido_reset_timeout_navigate")
    if reset_timeout_body is None or \
            "fido_ui_reset_credentials" in reset_timeout_body:
        errors.append(
            "keyboard_gui_fido.c: reset timeout navigation must not reset"
        )
    prepare_body = _c_function_body(fido_gui, "fido_screen_prepare")
    if prepare_body is None:
        errors.append("keyboard_gui_fido.c: missing fido_screen_prepare")
    else:
        reset_branch = prepare_body.find("kind == FIDO_SCREEN_RESET")
        confirm_pos = prepare_body.find("FIDO_RESET_CONFIRM", reset_branch)
        timer_pos = prepare_body.find("reset_timer_active = true", reset_branch)
        render_pos = prepare_body.find("fido_screen_render", reset_branch)
        unavailable_pos = prepare_body.find("FIDO_RESET_UNAVAILABLE", reset_branch)
        if reset_branch < 0 or confirm_pos < 0 or timer_pos < 0 or \
                render_pos < 0 or unavailable_pos < 0 or not (
                    reset_branch < confirm_pos < render_pos and
                    reset_branch < timer_pos < render_pos):
            errors.append(
                "keyboard_gui_fido.c: Reset Credentials must start in CONFIRM with "
                "10 s timer before rendering and use UNAVAILABLE without backend/status"
            )
    if '"Reset SSH keys?"' not in fido_gui_raw or \
            '"Enter=Confirm Esc=Cancel"' not in fido_gui_raw:
        errors.append(
            "keyboard_gui_fido.c: reset confirmation card/Enter-Esc hint missing"
        )

    # Toggle action: refresh status before/after and call backend once only.
    if len(list(_call_matches(fido_gui, "fido_ui_set_enabled"))) != 1:
        errors.append(
            "keyboard_gui_fido.c: enable/disable backend call must appear exactly once"
        )
    toggle_body = _c_function_body(fido_gui, "fido_toggle_action")
    if toggle_body is None or \
            "fido_screen_refresh_status" not in toggle_body or \
            "fido_ui_set_enabled" not in toggle_body:
        errors.append(
            "keyboard_gui_fido.c: toggle action must refresh status and call set_enabled"
        )
    else:
        first_refresh = toggle_body.find("fido_screen_refresh_status")
        call_pos = toggle_body.find("fido_ui_set_enabled")
        if not (0 <= first_refresh < call_pos):
            errors.append(
                "keyboard_gui_fido.c: toggle action must read status before set_enabled"
            )

    # Release-held-keys hook wraps clear_keyboard in current-task bypass.
    release_body = _c_function_body(gui, "keyboard_gui_release_held_keys")
    if release_body is None:
        errors.append("keyboard_gui.c: missing keyboard_gui_release_held_keys")
    else:
        on_pos = release_body.find("keyboard_gui_set_input_bypass(true)")
        clear_pos = release_body.find("clear_keyboard()")
        off_pos = release_body.find("keyboard_gui_set_input_bypass(false)")
        if min(on_pos, clear_pos, off_pos) < 0 or not (
                on_pos < clear_pos < off_pos):
            errors.append(
                "keyboard_gui.c: release-held-keys must bypass capture around the zero report"
            )
    if "fido_ui_poll" not in (_c_function_body(gui, "keyboard_gui_update") or ""):
        errors.append("keyboard_gui.c: keyboard_gui_update must poll FIDO timers")

    # Prompt overlay uses top layer, opaque full-screen, no scroll, static reuse.
    overlay_body = _c_function_body(fido_gui, "fido_prompt_ensure_overlay")
    if overlay_body is None:
        errors.append("keyboard_gui_fido.c: missing prompt overlay builder")
    else:
        for marker in ("lv_layer_top()", "LV_OPA_COVER", "LCD_WIDTH", "LCD_HEIGHT"):
            if marker not in overlay_body:
                errors.append(
                    f"keyboard_gui_fido.c: prompt overlay must use {marker}"
                )
    if "LV_OBJ_FLAG_SCROLLABLE" not in fido_gui:
        errors.append(
            "keyboard_gui_fido.c: FIDO containers must disable scrolling"
        )
    if overlay_body is not None:
        for marker in (
            "FIDO_PROMPT_WIDTH_PX", "FIDO_PROMPT_HEADER_HEIGHT_PX",
            "FIDO_PROMPT_CONTENT_HEIGHT_PX", "FIDO_PROMPT_PAD_PX",
            "FIDO_PROMPT_CARD_BORDER_PX",
        ):
            if marker not in overlay_body:
                errors.append(
                    f"keyboard_gui_fido.c: prompt overlay must use {marker}"
                )
        if "FIDO_CONTENT_WIDTH_PX" in overlay_body or \
                "FIDO_CONTENT_HEIGHT_PX" in overlay_body:
            errors.append(
                "keyboard_gui_fido.c: prompt overlay children must use bordered "
                "inner-box metrics, not the full screen content metrics"
            )

    # Function keys bypass the GUI key gate, so the keymap boundary must
    # suppress all side effects while a modal FIDO prompt is active.
    function_key_h_path = root / "components" / "keymap" / "include" / "function_key.h"
    function_key_c_path = root / "components" / "keymap" / "function_key.c"
    for label, path in (("function_key.h", function_key_h_path),
                        ("function_key.c", function_key_c_path)):
        if not path.is_file():
            errors.append(f"FIDO UI: missing {label}")
    if function_key_h_path.is_file() and function_key_c_path.is_file():
        fk_h = strip_c(function_key_h_path.read_text(encoding="utf-8"))
        fk_c = strip_c(function_key_c_path.read_text(encoding="utf-8"))
        if "function_key_set_suppression_callback" not in fk_h or \
                "function_key_suppression_fn" not in fk_h:
            errors.append(
                "function_key.h: missing modal suppression callback contract"
            )
        fk_body = _c_function_body(fk_c, "process_function_key")
        if fk_body is None:
            errors.append("function_key.c: missing process_function_key")
        else:
            supp_pos = fk_body.find("s_suppression_fn")
            switch_pos = fk_body.find("switch (keycode)")
            if supp_pos < 0 or switch_pos < 0 or \
                    not (supp_pos < switch_pos) or \
                    "return ESP_OK" not in fk_body[:switch_pos]:
                errors.append(
                    "function_key.c: process_function_key must check suppression "
                    "before any function-key side effect"
                )
        gui_init_body = _c_function_body(gui, "keyboard_gui_init")
        if gui_init_body is None or \
                "function_key_set_suppression_callback(fido_ui_prompt_is_active)" \
                not in gui_init_body:
            errors.append(
                "keyboard_gui.c: keyboard_gui_init must register the FIDO prompt "
                "function-key suppression callback"
            )
        picker_handler_body = _c_function_body(
            gui, "open_password_picker_event_handler")
        if picker_handler_body is None or \
                "fido_ui_prompt_is_active" not in picker_handler_body:
            errors.append(
                "keyboard_gui.c: password picker event handler must check "
                "fido_ui_prompt_is_active"
            )
        picker_request_body = _c_function_body(
            gui, "keyboard_gui_passwords_request_open")
        if picker_request_body is None or \
                "fido_ui_prompt_is_active" not in picker_request_body:
            errors.append(
                "keyboard_gui.c: password picker request must check "
                "fido_ui_prompt_is_active"
            )

    # Build wiring and docs.
    if "fido_ui.c" not in cmake or "keyboard_gui_fido.c" not in cmake:
        errors.append("display/CMakeLists.txt: missing FIDO UI sources")
    if "test_fido_ui" not in makefile or "./test_fido_ui" not in makefile:
        errors.append("tests/Makefile: FIDO UI host test missing from test target")
    for name in ("README.md", "README_CN.md"):
        doc_path = root / name
        if not doc_path.is_file():
            errors.append(f"FIDO UI: missing {name}")
            continue
        text = doc_path.read_text(encoding="utf-8")
        if "Security Key" not in text:
            errors.append(f"{name}: LCD menu must list Security Key")
        if not ("Phase 1" in text or "第一阶段" in text) or "U2F" not in text:
            errors.append(
                f"{name}: Security Key note must document the Phase 1 U2F/CTAP1 backend"
            )
        if "Unsupported" not in text:
            errors.append(
                f"{name}: Security Key note must state Unsupported until backend enabled"
            )
        if name == "README.md":
            if "result banner" not in text or "consumed" not in text:
                errors.append(
                    "README.md: result banner dismissal/consumption UX must be documented"
                )
        else:
            if "结果提示" not in text or "消耗" not in text:
                errors.append(
                    "README_CN.md: result banner dismissal/consumption UX must be documented"
                )

def check_password_restore_invariants(root, errors):
    restore_hdr_path = root / "components" / "password_manager" / "include" / "password_restore.h"
    restore_path = root / "components" / "password_manager" / "password_restore.c"
    vault_hdr_path = root / "components" / "password_manager" / "include" / "password_vault.h"
    vault_path = root / "components" / "password_manager" / "password_vault.c"
    backup_hdr_path = root / "components" / "password_manager" / "include" / "password_backup.h"
    backup_path = root / "components" / "password_manager" / "password_backup.c"
    policy_hdr_path = root / "components" / "password_manager" / "include" / "password_policy.h"
    manager_path = root / "components" / "password_manager" / "password_manager.c"
    manager_hdr_path = root / "components" / "password_manager" / "include" / "password_manager.h"
    layout_hdr_path = root / "components" / "ble" / "private_include" / "layout_service.h"
    layout_path = root / "components" / "ble" / "layout_service.c"
    for path in (restore_hdr_path, restore_path, vault_hdr_path, vault_path,
                 backup_hdr_path, backup_path, policy_hdr_path, manager_path,
                 manager_hdr_path, layout_hdr_path, layout_path):
        if not path.is_file():
            errors.append(f"missing {path} for password restore/revision invariants")
            return

    restore_hdr = strip_c(restore_hdr_path.read_text(encoding="utf-8"))
    restore_code = strip_c(restore_path.read_text(encoding="utf-8"))
    vault_hdr_raw = vault_hdr_path.read_text(encoding="utf-8")
    vault_hdr = strip_c(vault_hdr_raw)
    vault_code = strip_c(vault_path.read_text(encoding="utf-8"))
    backup_hdr = strip_c(backup_hdr_path.read_text(encoding="utf-8"))
    backup_code = strip_c(backup_path.read_text(encoding="utf-8"))
    policy_hdr = strip_c(policy_hdr_path.read_text(encoding="utf-8"))
    manager_code = strip_c(manager_path.read_text(encoding="utf-8"))
    manager_hdr = strip_c(manager_hdr_path.read_text(encoding="utf-8"))
    layout_hdr = strip_c(layout_hdr_path.read_text(encoding="utf-8"))
    layout_code = strip_c(layout_path.read_text(encoding="utf-8"))

    def require_define(text, name, value, where):
        if not re.search(
            r"#\s*define\s+" + re.escape(name) + r"\s+" + re.escape(value) + r"(?=\s|$)",
            text,
        ):
            errors.append(f"{where}: missing {name} {value}")

    restore_defines = (
        ("PM_RESTORE_VERSION", "1u"),
        ("PM_RESTORE_RESULT_LEN", "8u"),
        ("PM_RESTORE_FRAME_MAX_LEN", "168u"),
        ("PM_RESTORE_MAX_RECORDS", "255u"),
        ("PM_RESTORE_META_FRAME_LEN", "86u"),
        ("PM_RESTORE_BEGIN_FRAME_LEN", "12u"),
        ("PM_RESTORE_BEGIN_SHORT_FRAME_LEN", "4u"),
        ("PM_RESTORE_RECORD_HEADER_LEN", "5u"),
        ("PM_RESTORE_RECORD_FRAME_MAX_LEN", "116u"),
        ("PM_RESTORE_COMMIT_FRAME_LEN", "10u"),
        ("PM_RESTORE_COMMIT_SHORT_FRAME_LEN", "2u"),
        ("PM_RESTORE_ABORT_FRAME_LEN", "2u"),
        ("PM_RESTORE_OPCODE_BEGIN", "5u"),
        ("PM_RESTORE_OPCODE_META", "6u"),
        ("PM_RESTORE_OPCODE_RECORD", "7u"),
        ("PM_RESTORE_OPCODE_COMMIT", "8u"),
        ("PM_RESTORE_OPCODE_ABORT", "9u"),
        ("PM_RESTORE_STATUS_OK", "0u"),
        ("PM_RESTORE_STATUS_INVALID_ARG", "1u"),
        ("PM_RESTORE_STATUS_FULL", "5u"),
        ("PM_RESTORE_STATUS_BUSY", "8u"),
        ("PM_RESTORE_STATUS_INTERNAL", "9u"),
        ("PM_RESTORE_STATUS_REVISION_STALE", "12u"),
        ("PM_RESTORE_STATUS_REVISION_REQUIRED", "13u"),
        ("PM_RESTORE_STATUS_NOT_ACTIVE", "14u"),
        ("PM_RESTORE_STATUS_SEQUENCE", "15u"),
        ("PM_RESTORE_STATUS_INCOMPLETE", "16u"),
    )
    for name, value in restore_defines:
        require_define(restore_hdr, name, value, "password_restore.h")

    require_define(backup_hdr, "PM_BACKUP_KIND_REVISION", "3u", "password_backup.h")
    require_define(backup_hdr, "PM_BACKUP_REVISION_LEN", "8u", "password_backup.h")

    vault_defines = (
        ("PM_VAULT_SLOT_A", "0u"),
        ("PM_VAULT_SLOT_B", "1u"),
        ("PM_CONTROL_FORMAT_VERSION", "1u"),
        ("PM_CONTROL_BLOB_LEN", "16u"),
        ("PM_CONTROL_REVISION_OFFSET", "8u"),
    )
    for name, value in vault_defines:
        require_define(vault_hdr, name, value, "password_vault.h")
    for ns_name, ns_value in (
        ("PM_CONTROL_MAGIC_0", "'P'"),
        ("PM_CONTROL_MAGIC_1", "'C'"),
        ("PM_VAULT_NAMESPACE_A", "PM_NVS_NAMESPACE"),
        ("PM_VAULT_NAMESPACE_B", '"pwvault_b"'),
        ("PM_CONTROL_NAMESPACE", '"pwctl"'),
        ("PM_CONTROL_NVS_KEY", '"state"'),
    ):
        if not re.search(
            r"(?m)^[ \t]*#\s*define\s+" + ns_name + r"\s+" + re.escape(ns_value) + r"(?=\s|$)",
            vault_hdr_raw,
        ):
            errors.append(f"password_vault.h: missing {ns_name} {ns_value}")
    for needed in ("revision_read", "revision_write", "pm_vault_get_revision",
                   "pm_vault_control_encode", "pm_vault_control_decode"):
        if needed not in vault_hdr:
            errors.append(f"password_vault.h: missing {needed}")

    # Verify the fixed 84-byte metadata and 41..111-byte record v3 math.
    policy_defs = {}
    for match in re.finditer(
        r"#\s*define\s+(PM_[A-Z0-9_]+)\s+(\d+)u?\b", policy_hdr
    ):
        policy_defs[match.group(1)] = int(match.group(2))
    expected_math = {
        "PM_NAME_MIN_LEN": 1,
        "PM_NAME_MAX_LEN": 15,
        "PM_PASSWORD_MIN_LEN": 8,
        "PM_PASSWORD_MAX_LEN": 64,
        "PM_NONCE_LEN": 12,
        "PM_TAG_LEN": 16,
        "PM_KEY_LEN": 32,
        "PM_SALT_LEN": 16,
        "PM_RECORD_HEADER_FIXED_LEN": 4,
        "PM_RECORD_FORMAT_VERSION": 3,
        "PM_META_FORMAT_VERSION": 1,
    }
    for name, value in expected_math.items():
        if policy_defs.get(name) != value:
            errors.append(f"password_policy.h: {name} must be {value}")
    if all(name in policy_defs for name in expected_math):
        record_min = (policy_defs["PM_RECORD_HEADER_FIXED_LEN"] +
                      policy_defs["PM_NAME_MIN_LEN"] +
                      policy_defs["PM_NONCE_LEN"] +
                      policy_defs["PM_PASSWORD_MIN_LEN"] +
                      policy_defs["PM_TAG_LEN"])
        record_max = (policy_defs["PM_RECORD_HEADER_FIXED_LEN"] +
                      policy_defs["PM_NAME_MAX_LEN"] +
                      policy_defs["PM_NONCE_LEN"] +
                      policy_defs["PM_PASSWORD_MAX_LEN"] +
                      policy_defs["PM_TAG_LEN"])
        meta_len = (2 + 1 + 1 + 4 + policy_defs["PM_SALT_LEN"] +
                    policy_defs["PM_NONCE_LEN"] + policy_defs["PM_KEY_LEN"] +
                    policy_defs["PM_TAG_LEN"])
        if record_min != 41 or record_max != 111:
            errors.append("password_policy.h: v3 record bounds must stay 41..111 bytes")
        if meta_len != 84:
            errors.append("password_policy.h: metadata blob must stay 84 bytes")
        if record_max + 5 != 116:
            errors.append("password_restore.h: record frame max must stay 116 bytes")
        if meta_len + 2 != 86:
            errors.append("password_restore.h: META frame length must stay 86 bytes")

    # Restore engine must stay pure: no logging/decryption/unlock/v2 handling.
    for forbidden in ("ESP_LOG", "printf", "puts", "fprintf", "aes_gcm_decrypt",
                      "aes_gcm_encrypt", "pbkdf2_sha256", "pm_vault_unlock",
                      "vault_key", "unlocked", "PM_RECORD_FORMAT_VERSION"):
        if re.search(r"\b" + re.escape(forbidden) + r"\b", restore_code):
            errors.append(f"password_restore.c: forbidden symbol {forbidden}")
        if re.search(r"\b" + re.escape(forbidden) + r"\b", restore_hdr):
            errors.append(f"password_restore.h: forbidden symbol {forbidden}")
    for needed in ("pm_meta_parse_blob", "pm_record_parse_blob",
                   "pm_name_canonical_equal", "pm_name_is_reserved",
                   "PM_RESTORE_STATUS_REVISION_STALE",
                   "PM_RESTORE_STATUS_REVISION_REQUIRED",
                   "PM_RESTORE_STATUS_NOT_ACTIVE",
                   "PM_RESTORE_STATUS_SEQUENCE",
                   "PM_RESTORE_STATUS_INCOMPLETE", "UINT64_MAX"):
        if needed not in restore_code:
            errors.append(f"password_restore.c: missing {needed}")
    restore_functions = _extract_functions(restore_code)
    reset_body = restore_functions.get("pm_restore_reset")
    if reset_body is None or "restore_discard_stage" not in reset_body:
        errors.append("password_restore.c: reset must clear session and stale staging")
    factory_body = restore_functions.get("pm_restore_factory_reset")
    if factory_body is None or "control_clear" not in factory_body or (
        factory_body.count("clear_namespace") < 2
    ):
        errors.append(
            "password_restore.c: factory reset must clear both vault namespaces and control"
        )
    commit_body = restore_functions.get("restore_handle_commit")
    if commit_body is None:
        errors.append("password_restore.c: missing restore_handle_commit")
    else:
        for needed in ("restore_validate_stage", "control_write", "pm_vault_lock",
                       "pm_lockout_init", "clear_namespace", "UINT64_MAX",
                       "restore_discard_stage"):
            if needed not in commit_body:
                errors.append(f"password_restore.c: commit must use {needed}")
    begin_body = restore_functions.get("restore_handle_begin")
    if begin_body is None or "restore_clear_inactive_with_ctrl" not in begin_body:
        errors.append("password_restore.c: begin must clear staging and start inactive slot")
    record_body = restore_functions.get("restore_handle_record")
    if record_body is None or "restore_staged_name_exists" not in record_body:
        errors.append("password_restore.c: record must reject duplicate canonical names")

    # Vault mutation/revision hooks and control codec.
    for needed in ("pm_vault_revision_reserve", "pm_vault_revision_rollback",
                   "pm_vault_get_revision", "pm_vault_control_encode",
                   "pm_vault_control_decode", "UINT64_MAX"):
        if needed not in vault_code:
            errors.append(f"password_vault.c: missing {needed}")
    vault_functions = _extract_functions(vault_code)
    for func in ("pm_vault_setup", "pm_vault_add_keyed", "pm_vault_manage_update",
                 "pm_vault_delete", "pm_vault_manage_delete"):
        body = vault_functions.get(func)
        if body is None:
            errors.append(f"password_vault.c: missing {func}")
        elif ("pm_vault_revision_reserve" not in body or
              "pm_vault_revision_rollback" not in body):
            errors.append(
                f"password_vault.c: {func} must reserve and roll back revision"
            )
    if "revision_read" not in vault_functions.get("pm_vault_get_revision", ""):
        errors.append("password_vault.c: pm_vault_get_revision must read revision callback")
    decode_body = vault_functions.get("pm_vault_control_decode", "")
    for needed in ("PM_CONTROL_MAGIC_0", "PM_CONTROL_MAGIC_1",
                   "PM_CONTROL_FORMAT_VERSION", "PM_CONTROL_BLOB_LEN"):
        if needed not in decode_body:
            errors.append(f"password_vault.c: control decode must validate {needed}")

    # Partial-apply revision retention: roll back only when old state is intact.
    update_body = vault_functions.get("pm_vault_manage_update", "")
    for needed in ("keep_revision", "old_present", "kv_exists",
                   "result != PM_OK && !keep_revision"):
        if needed not in update_body:
            errors.append(f"password_vault.c: manage_update partial-apply guard missing {needed}")
    for func in ("pm_vault_delete", "pm_vault_manage_delete"):
        body = vault_functions.get(func, "")
        if "kv_exists" not in body or "> 0" not in body or \
           "pm_vault_revision_rollback" not in body:
            errors.append(f"password_vault.c: {func} must roll back only if key remains present")
    for func in ("pm_vault_setup", "pm_vault_add_keyed"):
        body = vault_functions.get(func, "")
        if "keep_revision" not in body or "kv_exists" not in body:
            errors.append(f"password_vault.c: {func} write failure must verify state before rollback")

    # C++ guard must remain one opening and one closing block.
    if vault_hdr_raw.count("#ifdef __cplusplus") != 2:
        errors.append("password_vault.h: must have one C++ opening and one closing #ifdef block")
    if vault_hdr_raw.count("#endif") != 2:
        errors.append("password_vault.h: must have exactly two #endif directives")
    if len(re.findall(r"#ifdef __cplusplus\s*}\s*#endif", vault_hdr_raw)) != 1:
        errors.append("password_vault.h: must have exactly one C++ closing block at EOF")

    # Backup kind 3 reads revision through the vault layer and never writes.
    if "pm_vault_get_revision" not in backup_code:
        errors.append("password_backup.c: kind 3 must read vault revision")
    if "PM_BACKUP_KIND_REVISION" not in backup_code or "PM_BACKUP_REVISION_LEN" not in backup_code:
        errors.append("password_backup.c: missing kind 3 revision select")
    if re.search(r"\b(?:kv_write|kv_erase|pm_vault_unlock|aes_gcm_decrypt|"
                 r"pbkdf2_sha256|vault_key|unlocked)\b", backup_code):
        errors.append("password_backup.c: kind 3 must remain read-only/crypto-free")

    # Adapter wiring: double-buffer namespaces, control state, restore API.
    for needed in ("PM_CONTROL_NAMESPACE", "PM_CONTROL_NVS_KEY", "PM_CONTROL_BLOB_LEN",
                   "PM_VAULT_NAMESPACE_B", "PM_VAULT_SLOT_A", "PM_VAULT_SLOT_B",
                   "esp_control_read", "esp_control_write", "esp_control_clear",
                   "esp_revision_read", "esp_revision_write",
                   "pm_restore_init", "pm_restore_execute", "pm_restore_reset",
                   "pm_restore_factory_reset", "nvs_clear_ns", "vault_ns_for_slot",
                   ".revision_read = esp_revision_read",
                   ".revision_write = esp_revision_write",
                   "pm_restore_reset(&s_restore)",
                   "pm_restore_execute(&s_restore"):
        if needed not in manager_code:
            errors.append(f"password_manager.c: missing {needed} for restore/revision wiring")
    if "password_manager_restore_command" not in manager_hdr or \
       "password_manager_restore_reset" not in manager_hdr or \
       "password_manager_factory_reset" not in manager_hdr:
        errors.append("password_manager.h: missing restore/reset/factory-reset API")
    manager_raw = manager_path.read_text(encoding="utf-8")
    for line in manager_raw.splitlines():
        if "ESP_LOG" not in line:
            continue
        lowered = line.lower()
        if "%s" in line or re.search(
            r"\b(?:frame|blob|secret|password|name)\b", lowered
        ):
            errors.append("password_manager.c: logs must not include frames/blobs/secrets")
            break
    manager_functions = _extract_functions(manager_code)
    restore_cmd_body = manager_functions.get("password_manager_restore_command", "")
    if "memcpy(s_admin_result, result, PM_RESTORE_RESULT_LEN)" not in restore_cmd_body:
        errors.append("password_manager.c: restore command must store latest result before response")
    if "s_admin_mutex" not in restore_cmd_body:
        errors.append("password_manager.c: restore command must use shared admin busy flag")

    # Factory reset fail-closed state, backup-session reset hook, NVS adapter.
    factory_body = manager_functions.get("password_manager_factory_reset", "")
    for needed in ("pm_vault_lock(&s_vault)", "pm_lockout_init(&s_vault.lockout)",
                   "reset_ctx", "pm_restore_factory_reset(&reset_restore)",
                   "esp_control_read(&s_nvs_ctx, &ctrl)",
                   "s_nvs_ctx.active_slot = PM_VAULT_SLOT_A",
                   "s_nvs_ctx.control_present = false",
                   "invoke_backup_reset_hook", "vault_state_unlock()"):
        if needed not in factory_body:
            errors.append(f"password_manager.c: factory reset missing {needed}")
    clear_pos = factory_body.find("pm_restore_factory_reset(&reset_restore)")
    active_pos = factory_body.find("s_nvs_ctx.active_slot = PM_VAULT_SLOT_A")
    unlock_pos = factory_body.rfind("vault_state_unlock()")
    hook_pos = factory_body.rfind("invoke_backup_reset_hook()")
    if clear_pos < 0 or active_pos < 0 or clear_pos > active_pos:
        errors.append("password_manager.c: factory reset must not mutate live active slot before clear")
    if unlock_pos < 0 or hook_pos < 0 or unlock_pos > hook_pos:
        errors.append("password_manager.c: factory reset hook must run outside vault mutex")
    if "commit_ok" not in restore_cmd_body or \
       restore_cmd_body.find("invoke_backup_reset_hook()") < 0:
        errors.append("password_manager.c: successful restore commit must invoke backup reset hook")
    if "vault_state_unlock()" in restore_cmd_body and \
       restore_cmd_body.find("vault_state_unlock()") > restore_cmd_body.find("invoke_backup_reset_hook()"):
        errors.append("password_manager.c: restore commit hook must run outside vault mutex")
    if "invoke_backup_reset_hook" not in manager_functions.get(
        "password_manager_set_backup_reset_hook", ""
    ) and "s_backup_reset_hook" not in manager_functions.get(
        "password_manager_set_backup_reset_hook", ""
    ):
        errors.append("password_manager.c: missing backup reset hook setter")
    if "password_manager_set_backup_reset_hook" not in manager_hdr:
        errors.append("password_manager.h: missing backup reset hook API")
    if "password_manager_set_backup_reset_hook(clear_vault_backup_sessions)" not in layout_code:
        errors.append("layout_service.c: must register backup reset hook at service init")

    err_map_body = manager_functions.get("nvs_err_to_kv", "")
    if "ESP_ERR_NVS_NOT_ENOUGH_SPACE" not in err_map_body or \
       "PM_KV_ERR_FULL" not in err_map_body:
        errors.append("password_manager.c: nvs_err_to_kv must map no-space to PM_KV_ERR_FULL")
    write_ns_body = manager_functions.get("nvs_kv_write_ns", "")
    if write_ns_body.count("nvs_err_to_kv(err)") < 2:
        errors.append("password_manager.c: nvs_kv_write_ns must map open/set/commit errors")
    for func in ("nvs_kv_erase_ns", "nvs_clear_ns"):
        body = manager_functions.get(func, "")
        if body.count("nvs_open(") < 2 or "NVS_READONLY" not in body or \
           "NVS_READWRITE" not in body:
            errors.append(f"password_manager.c: {func} must probe read-only before creating namespace")
    read_ns_body = manager_functions.get("nvs_kv_read_ns", "")
    if "NVS_READONLY" not in read_ns_body:
        errors.append("password_manager.c: nvs_kv_read_ns must open read-only")

    # No new GATT characteristics; handle count remains 32; dispatch/reset wiring.
    password_char_defs = re.findall(
        r"#\s*define\s+(PASSWORD_[A-Z0-9_]+_CHAR_UUID)\b", layout_hdr
    )
    if sorted(password_char_defs) != sorted([
        "PASSWORD_BACKUP_DATA_CHAR_UUID",
        "PASSWORD_BACKUP_SELECT_CHAR_UUID",
        "PASSWORD_ADMIN_COMMAND_CHAR_UUID",
        "PASSWORD_ADMIN_RESULT_CHAR_UUID",
    ]):
        errors.append("layout_service.h: password vault must not add GATT characteristic UUIDs")
    if len(re.findall(r"\besp_ble_gatts_add_char\s*\(", layout_code)) != 13:
        errors.append("layout_service.c: characteristic registration count must stay 13")
    count_match = re.search(r"#\s*define\s+LAYOUT_SERVICE_HANDLE_COUNT\s+(\d+)\b", layout_code)
    if not count_match or int(count_match.group(1)) != 32:
        errors.append("layout_service.c: LAYOUT_SERVICE_HANDLE_COUNT must stay 32")
    for needed in ("password_manager_restore_command",
                   "password_manager_restore_reset",
                   "PM_RESTORE_OPCODE_BEGIN", "PM_RESTORE_OPCODE_ABORT",
                   "PM_RESTORE_OPCODE_COMMIT", "PM_RESTORE_STATUS_OK",
                   "clear_vault_backup_sessions"):
        if needed not in layout_code:
            errors.append(f"layout_service.c: missing restore wiring {needed}")
    if len(re.findall(r"\bpassword_manager_restore_reset\s*\(", layout_code)) < 2:
        errors.append("layout_service.c: restore reset must run on disconnect and service init")
    write_pos = layout_code.find("case ESP_GATTS_WRITE_EVT:")
    exec_pos = layout_code.find("case ESP_GATTS_EXEC_WRITE_EVT:")
    if write_pos >= 0 and exec_pos > write_pos:
        write_section = layout_code[write_pos:exec_pos]
        if not re.search(
            r"password_manager_restore_command\s*\(\s*param->write\.value\s*,\s*param->write\.len\b",
            write_section,
        ):
            errors.append("layout_service.c: E104 restore dispatch must pass the complete frame")
        if not re.search(
            r"password_manager_restore_command\s*\(\s*param->write\.value\s*,\s*param->write\.len\b[\s\S]{0,220}"
            r"PM_RESTORE_OPCODE_COMMIT[\s\S]{0,220}PM_RESTORE_STATUS_OK[\s\S]{0,220}"
            r"clear_vault_backup_sessions\s*\(",
            write_section,
        ):
            errors.append("layout_service.c: restore commit success must clear backup sessions")
        e104 = re.search(
            r"param->write\.handle\s*==\s*password_admin_command_char_handle",
            write_section,
        )
        if e104:
            next_branch = write_section.find("param->write.handle == layout_char_handle",
                                             e104.end())
            window = write_section[e104.end(): next_branch if next_branch > 0 else e104.end() + 1200]
            if re.search(r"\b(?:ESP_LOG\w*|printf|puts)\b", window):
                errors.append("layout_service.c: restore E104 branch must not log frames")
    helper = _extract_functions(layout_code).get("clear_vault_backup_sessions")
    if helper is None or "pm_backup_session_clear" not in helper:
        errors.append("layout_service.c: missing backup session clearing helper")

    # Legacy rNN/v2 compatibility must not be reintroduced anywhere in the
    # password manager core/adapter paths.
    for path, code in (
        (vault_path, vault_code),
        (restore_path, restore_code),
        (backup_path, backup_code),
        (manager_path, manager_code),
    ):
        for legacy in ("legacy", "migrate", "compat", "rnn"):
            if re.search(r"\b" + legacy + r"[A-Za-z0-9_]*\b", code, re.I):
                errors.append(
                    f"{path.name}: legacy/v2 compatibility symbol reintroduced ({legacy})"
                )
                break
        if re.search(r"\bv2\b", code, re.I):
            errors.append(f"{path.name}: legacy v2 compatibility reintroduced")



def check_fido_ctaphid_invariants(root, errors):
    hid_dir = root / "components" / "hid_desc"
    fido_dir = root / "components" / "fido"
    hid_h_path = hid_dir / "include" / "hid_desc.h"
    hid_c_path = hid_dir / "hid_desc.c"
    hid_cmake_path = hid_dir / "CMakeLists.txt"
    fido_h_path = fido_dir / "include" / "fido_ctaphid.h"
    fido_c_path = fido_dir / "fido_ctaphid.c"
    fido_usb_h_path = fido_dir / "include" / "fido_usb.h"
    fido_usb_c_path = fido_dir / "fido_usb.c"
    fido_cmake_path = fido_dir / "CMakeLists.txt"
    main_c_path = root / "main" / "mk32_main.c"
    main_cmake_path = root / "main" / "CMakeLists.txt"
    test_c_path = root / "tests" / "test_fido_ctaphid.c"
    test_usb_c_path = root / "tests" / "test_fido_usb.c"
    makefile_path = root / "tests" / "Makefile"
    required_paths = (
        ("hid_desc.h", hid_h_path),
        ("hid_desc.c", hid_c_path),
        ("hid_desc/CMakeLists.txt", hid_cmake_path),
        ("fido_ctaphid.h", fido_h_path),
        ("fido_ctaphid.c", fido_c_path),
        ("fido_usb.h", fido_usb_h_path),
        ("fido_usb.c", fido_usb_c_path),
        ("fido/CMakeLists.txt", fido_cmake_path),
        ("main/mk32_main.c", main_c_path),
        ("main/CMakeLists.txt", main_cmake_path),
        ("test_fido_ctaphid.c", test_c_path),
        ("test_fido_usb.c", test_usb_c_path),
        ("tests/Makefile", makefile_path),
    )
    missing = False
    for label, path in required_paths:
        if not path.is_file():
            errors.append(f"FIDO CTAPHID: missing {label}")
            missing = True
    if missing:
        return

    hid_h_raw = hid_h_path.read_text(encoding="utf-8")
    hid_c_raw = hid_c_path.read_text(encoding="utf-8")
    hid_h = strip_c(hid_h_raw)
    hid_c = strip_c(hid_c_raw)
    fido_h = strip_c(fido_h_path.read_text(encoding="utf-8"))
    fido_c = strip_c(fido_c_path.read_text(encoding="utf-8"))
    fido_usb_h = strip_c(fido_usb_h_path.read_text(encoding="utf-8"))
    fido_usb_c = strip_c(fido_usb_c_path.read_text(encoding="utf-8"))

    for pattern, description in (
        (r"\bITF_NUM_BOOT_KB\s*=\s*0\b", "ITF_NUM_BOOT_KB=0"),
        (r"\bITF_NUM_COMPOSITE\s*=\s*1\b", "ITF_NUM_COMPOSITE=1"),
        (r"\bITF_NUM_FIDO\s*=\s*2\b", "ITF_NUM_FIDO=2"),
        (r"\bITF_NUM_TOTAL\s*=\s*3\b", "ITF_NUM_TOTAL=3"),
        (r"#\s*define\s+FIDO_EPSIZE\s+64u?\b", "FIDO_EPSIZE=64"),
    ):
        if not re.search(pattern, hid_h):
            errors.append(f"hid_desc.h: missing {description}")

    for pattern, description in (
        (r"#\s*define\s+EPNUM_FIDO_OUT\s+0[xX]0*1\b", "EPNUM_FIDO_OUT=0x01"),
        (r"#\s*define\s+EPNUM_FIDO_IN\s+0[xX]81\b", "EPNUM_FIDO_IN=0x81"),
    ):
        if not re.search(pattern, hid_c):
            errors.append(f"hid_desc.c: missing {description}")

    compact_hid = re.sub(r"\s+", " ", hid_c)
    if not re.search(
        r"\bTUSB_DESC_TOTAL_LEN\s*=\s*TUD_CONFIG_DESC_LEN\s*\+\s*"
        r"TUD_HID_DESC_LEN\s*\*\s*2\s*\+\s*TUD_HID_INOUT_DESC_LEN\b",
        compact_hid,
    ):
        errors.append(
            "hid_desc.c: TUSB_DESC_TOTAL_LEN must include TUD_HID_INOUT_DESC_LEN"
        )
    if not re.search(
        r"_Static_assert\s*\(\s*TUSB_DESC_TOTAL_LEN\s*==\s*91\b", hid_c
    ):
        errors.append("hid_desc.c: missing 91-byte configuration descriptor assert")

    expected_fido_desc = [
        0x06, 0xD0, 0xF1, 0x09, 0x01, 0xA1, 0x01, 0x09, 0x20,
        0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x40,
        0x81, 0x02, 0x09, 0x21, 0x15, 0x00, 0x26, 0xFF, 0x00,
        0x75, 0x08, 0x95, 0x40, 0x91, 0x02, 0xC0,
    ]
    desc_match = re.search(r"\bdesc_fido_report\s*\[\s*\]\s*=\s*\{([^}]*)\}", hid_c)
    if desc_match is None:
        errors.append("hid_desc.c: missing literal desc_fido_report")
    else:
        raw_bytes = re.findall(r"0x[0-9A-Fa-f]+|\b\d+\b", desc_match.group(1))
        actual = []
        for token in raw_bytes:
            try:
                actual.append(int(token, 0))
            except ValueError:
                errors.append(f"hid_desc.c: invalid FIDO report byte {token!r}")
        if actual != expected_fido_desc:
            errors.append(
                "hid_desc.c: desc_fido_report must match the 34-byte 0xF1D0/0x01 "
                "64-byte IN/OUT descriptor"
            )

    if not re.search(
        r"TUD_HID_INOUT_DESCRIPTOR\s*\(\s*ITF_NUM_FIDO\s*,[\s\S]*?"
        r"EPNUM_FIDO_OUT\s*,\s*EPNUM_FIDO_IN\s*,\s*FIDO_EPSIZE\s*,\s*1\s*\)",
        hid_c,
    ):
        errors.append(
            "hid_desc.c: FIDO interface must use TUD_HID_INOUT_DESCRIPTOR with "
            "EPNUM_FIDO_OUT/EPNUM_FIDO_IN/FIDO_EPSIZE/interval 1"
        )

    report_body = _c_function_body(hid_c, "tud_hid_descriptor_report_cb")
    if report_body is None:
        errors.append("hid_desc.c: missing tud_hid_descriptor_report_cb")
    else:
        for token in (
            "ITF_NUM_BOOT_KB", "desc_boot_report",
            "ITF_NUM_COMPOSITE", "desc_hid_report",
            "ITF_NUM_FIDO", "desc_fido_report",
        ):
            if token not in report_body:
                errors.append(
                    f"hid_desc.c: tud_hid_descriptor_report_cb missing {token}"
                )
        default_match = re.search(
            r"\bdefault\s*:\s*return\s+([A-Za-z_][A-Za-z0-9_]*)\s*;", report_body
        )
        if default_match is None:
            errors.append("hid_desc.c: report callback needs a safe default branch")
        elif default_match.group(1) == "desc_fido_report":
            errors.append("hid_desc.c: unknown HID instance must not return desc_fido_report")

    set_report_body = _c_function_body(hid_c, "tud_hid_set_report_cb")
    if set_report_body is None:
        errors.append("hid_desc.c: missing tud_hid_set_report_cb")
    else:
        if "fido_usb_receive" not in set_report_body:
            errors.append("hid_desc.c: FIDO OUT path must call fido_usb_receive")
        fido_blocks = [
            block
            for block in _find_if_blocks(set_report_body)
            if "ITF_NUM_FIDO" in block["cond"]
            and "fido_usb_receive" in block["then_body"]
        ]
        if not fido_blocks:
            errors.append(
                "hid_desc.c: FIDO OUT routing must be guarded by instance == ITF_NUM_FIDO"
            )
        else:
            block = fido_blocks[0]
            if "return" not in block["then_body"]:
                errors.append("hid_desc.c: FIDO OUT branch must return before LED handling")
            caps_pos = set_report_body.find("caps_on")
            if caps_pos >= 0 and caps_pos < block["then_start"]:
                errors.append(
                    "hid_desc.c: FIDO OUT branch must run before keyboard LED handling"
                )
        if "caps_on" not in set_report_body or "KEYBOARD_LED_CAPSLOCK" not in set_report_body:
            errors.append("hid_desc.c: keyboard LED handling must remain for interfaces 0/1")

    protocol_body = _c_function_body(hid_c, "tud_hid_set_protocol_cb")
    if protocol_body is None:
        errors.append("hid_desc.c: missing tud_hid_set_protocol_cb")
    else:
        guard = re.search(
            r"if\s*\(([^)]*ITF_NUM_BOOT_KB[^)]*ITF_NUM_COMPOSITE[^)]*)\)\s*"
            r"\{\s*return\s*;\s*\}",
            protocol_body,
        )
        assign_pos = protocol_body.find("keyboard_protocol =")
        if guard is None:
            errors.append(
                "hid_desc.c: tud_hid_set_protocol_cb must guard keyboard interfaces 0/1"
            )
        elif assign_pos < 0 or assign_pos < guard.start():
            errors.append(
                "hid_desc.c: keyboard_protocol update must follow the interface guard"
            )

    complete_body = _c_function_body(hid_c, "tud_hid_report_complete_cb")
    if complete_body is None:
        errors.append("hid_desc.c: missing tud_hid_report_complete_cb")
    elif "ITF_NUM_FIDO" not in complete_body or not re.search(
        r"fido_usb_tx_(?:complete|pump)\s*\(", complete_body
    ):
        errors.append(
            "hid_desc.c: FIDO IN completion must call the transport TX pump"
        )

    failed_body = _c_function_body(hid_c, "tud_hid_report_failed_cb")
    if failed_body is None or "ITF_NUM_FIDO" not in failed_body or \
       "fido_usb_tx_failed" not in failed_body:
        errors.append("hid_desc.c: missing FIDO IN failure callback wiring")

    for cb in ("tud_umount_cb", "tud_suspend_cb", "tud_resume_cb"):
        body = _c_function_body(hid_c, cb)
        if body is None:
            errors.append(f"hid_desc.c: missing {cb}")
        elif "fido_usb_reset" not in body:
            errors.append(f"hid_desc.c: {cb} must reset/cancel CTAPHID state")
    mount_body = _c_function_body(hid_c, "tud_mount_cb")
    if mount_body is not None and "fido_usb_reset" not in mount_body:
        errors.append("hid_desc.c: tud_mount_cb must reset CTAPHID state")

    for pattern, description in (
        (r"#\s*define\s+FIDO_CTAPHID_PACKET_SIZE\s+64u?\b", "64-byte packet size"),
        (r"#\s*define\s+FIDO_CTAPHID_MAX_MESSAGE_SIZE\s+7609u?\b", "7609-byte max message"),
        (r"#\s*define\s+FIDO_CTAPHID_CHANNEL_TIMEOUT_MS\s+500u?\b", "500 ms timeout"),
        (r"#\s*define\s+FIDO_CTAPHID_MAX_CHANNELS\s+4u?\b", "4 channel slots"),
        (r"#\s*define\s+FIDO_CTAPHID_MAX_RESPONSE_PACKETS\s+129u?\b",
         "129 maximum response frames"),
        (r"#\s*define\s+FIDO_CTAPHID_STATUS_PROCESSING\s+1u?\b",
         "KEEPALIVE processing status 1"),
        (r"#\s*define\s+FIDO_CTAPHID_STATUS_UP_NEEDED\s+2u?\b",
         "KEEPALIVE up-needed status 2"),
    ):
        if not re.search(pattern, fido_h):
            errors.append(f"fido_ctaphid.h: missing {description}")
    if re.search(r"#\s*define\s+FIDO_CTAPHID_STATUS_PROCESSING\s+0u?\b", fido_h) or \
       re.search(r"#\s*define\s+FIDO_CTAPHID_STATUS_UP_NEEDED\s+1u?\b", fido_h):
        errors.append("fido_ctaphid.h: KEEPALIVE statuses must be 1/2 per CTAP 2.x")

    for token in ("fido_ctaphid_claim_dispatch", "fido_ctaphid_complete_dispatch",
                  "fido_ctaphid_zeroize_dispatch_buffers", "fido_ctaphid_release_dispatch"):
        if token not in fido_h or token not in fido_c:
            errors.append(f"fido_ctaphid: missing deferred dispatch API {token}")
    for token in ("fido_ctaphid_claim_dispatch", "fido_ctaphid_complete_dispatch",
                  "fido_ctaphid_zeroize_dispatch_buffers", "fido_ctaphid_release_dispatch"):
        if token not in fido_usb_c:
            errors.append(f"fido_usb.c: glue must use deferred dispatch API {token}")

    for label, raw_code in (
        ("fido_ctaphid.h", fido_h_path.read_text(encoding="utf-8")),
        ("fido_ctaphid.c", fido_c_path.read_text(encoding="utf-8")),
    ):
        for inc in re.findall(r"#\s*include\s*[<\"]([^>\"]+)[>\"]", raw_code):
            lower = inc.lower()
            if any(
                forbidden in lower
                for forbidden in (
                    "tinyusb", "tusb.h", "esp_", "freertos", "sdkconfig",
                    "hal_", "soc/", "driver/",
                )
            ):
                errors.append(
                    f"{label}: pure engine must not include TinyUSB/ESP-IDF header {inc!r}"
                )

    forbidden_fido = re.compile(
        r"\b(?:u2f|ctap1|ctap2|credentials?|attest\w*|private_key|nvs_\w*)\b",
        re.IGNORECASE,
    )
    for path in sorted(fido_dir.rglob("*")):
        if path.suffix not in (".c", ".h"):
            continue
        raw_code = path.read_text(encoding="utf-8")
        if forbidden_fido.search(strip_c(raw_code)):
            errors.append(
                f"{path.relative_to(root)}: must not contain U2F/CTAP credential "
                "logic symbols"
            )

    if not re.search(r"\bFIDO_USB_HID_INTERFACE\s+2u?\b", fido_usb_h):
        errors.append("fido_usb.h: FIDO_USB_HID_INTERFACE must be 2")
    if not re.search(r"#\s*define\s+FIDO_USB_RX_QUEUE_REPORTS\s+32u?\b", fido_usb_h):
        errors.append("fido_usb.h: bounded OUT-report ring must be 32 reports")
    for token in ("tud_hid_n_ready", "tud_hid_n_report", "fido_ctaphid_tx_peek",
                  "fido_ctaphid_tx_pop", "fido_ctaphid_tx_head_token",
                  "fido_usb_tx_failed", "s_rxq", "s_tx_event",
                  "FIDO_USB_RX_QUEUE_REPORTS"):
        if token not in fido_usb_c:
            errors.append(f"fido_usb.c: missing {token} in TX pump/queue glue")

    # Critical sections may contain only bounded flag/index updates and at most
    # 64-byte packet copies. Engine/RNG/TinyUSB/OSAL/loop/multi-KB operations
    # must all run in task context outside critical sections.
    critical_regions = _critical_regions(fido_usb_c)
    if len(critical_regions) < 5:
        errors.append("fido_usb.c: expected multiple short critical sections")
    allowed_critical_calls = {
        "portENTER_CRITICAL", "portEXIT_CRITICAL", "memcpy", "if",
    }
    forbidden_critical = (
        r"\bfido_ctaphid_\w+", r"\besp_\w+", r"\btud_\w+",
        r"\bxTask\w+", r"\bvTask\w+", r"\bdispatch\.handler\b",
        r"\bdispatch\.handler_ctx\b", r"\bhandler\s*\(",
        r"\bmemset\b", r"\bmemmove\b", r"\bstr[a-z]+\b",
        r"\b(?:malloc|calloc|realloc|free)\b", r"\bprintf\b", r"\bsnprintf\b",
        r"\bportMAX_DELAY\b", r"\bpdMS_TO_TICKS\b", r"\bwhile\b",
        r"\bfor\b", r"\bdo\b", r"\bsizeof\b", r"\bESP_\w+",
    )
    for _start, end, critical_body in critical_regions:
        if end is None:
            errors.append("fido_usb.c: portENTER_CRITICAL without matching exit")
            continue
        for call_name in re.findall(r"\b([A-Za-z_]\w*)\s*\(", critical_body):
            if call_name not in allowed_critical_calls:
                errors.append(
                    "fido_usb.c: critical section must not call "
                    f"{call_name} (only flag/index updates and bounded memcpy)"
                )
        for pattern in forbidden_critical:
            if re.search(pattern, critical_body):
                errors.append(
                    "fido_usb.c: critical section contains forbidden heavy/"
                    f"engine/TinyUSB/RNG/loop operation matching {pattern}"
                )
        for memcpy_match in re.finditer(r"\bmemcpy\s*\(", critical_body):
            open_paren = memcpy_match.end() - 1
            close_paren = _match_delimiter(critical_body, open_paren, "(", ")")
            args = critical_body[open_paren + 1:close_paren] if close_paren >= 0 else ""
            if not re.search(r"FIDO_CTAPHID_PACKET_SIZE\b|\b64u?\b", args):
                errors.append(
                    "fido_usb.c: critical-section memcpy must copy a bounded "
                    "64-byte packet only"
                )

    receive_body = _c_function_body(fido_usb_c, "fido_usb_receive")
    if receive_body is None:
        errors.append("fido_usb.c: missing fido_usb_receive")
    else:
        if "s_rxq" not in receive_body or "memcpy" not in receive_body:
            errors.append("fido_usb.c: fido_usb_receive must only queue the 64B report")
        for forbidden in ("fido_ctaphid_", "esp_", "tud_", "handler", "dispatch"):
            if forbidden in receive_body:
                errors.append(
                    f"fido_usb.c: fido_usb_receive must not call/process {forbidden}"
                )

    tick_body = _c_function_body(fido_usb_c, "fido_usb_tick")
    if tick_body is None:
        errors.append("fido_usb.c: missing fido_usb_tick")
    else:
        for marker in ("fido_usb_service_reset(", "fido_usb_drain_reports(",
                       "fido_usb_service_dispatch(", "fido_usb_pump(",
                       "fido_ctaphid_tick("):
            if marker not in tick_body:
                errors.append(f"fido_usb.c: fido_usb_tick missing {marker}")

    drain_body = _c_function_body(fido_usb_c, "fido_usb_drain_reports")
    if drain_body is None or "fido_ctaphid_handle_packet(" not in drain_body:
        errors.append("fido_usb.c: main-loop drain must call fido_ctaphid_handle_packet")

    for cb in ("fido_usb_tx_complete", "fido_usb_tx_failed", "fido_usb_reset"):
        cb_body = _c_function_body(fido_usb_c, cb)
        if cb_body is None:
            errors.append(f"fido_usb.c: missing callback {cb}")
            continue
        for forbidden in ("fido_ctaphid_", "tud_", "esp_", "handler", "dispatch"):
            if forbidden in cb_body:
                errors.append(
                    f"fido_usb.c: callback {cb} must only set short-protected flags"
                )

    for required in ("tud_ready", "tud_mounted", "tud_hid_n_ready", "tud_hid_n_report"):
        if required not in fido_usb_c:
            errors.append(f"fido_usb.c: missing {required} in task-context pump")
    if "portENTER_CRITICAL" in fido_usb_c and "fido_usb_pump(" not in fido_usb_c:
        errors.append("fido_usb.c: missing serialized task-context TX pump")
    failed_body = _c_function_body(hid_c, "tud_hid_report_failed_cb")
    if failed_body is not None and ("HID_REPORT_TYPE_INPUT" not in failed_body or
                                    "fido_usb_tx_failed" not in failed_body):
        errors.append(
            "hid_desc.c: tud_hid_report_failed_cb must route only FIDO INPUT failures"
        )
    if not re.search(
        r"_Static_assert\s*\(\s*CFG_TUD_HID_EP_BUFSIZE\s*>=\s*"
        r"(?:FIDO_CTAPHID_PACKET_SIZE|64u?)\b",
        fido_usb_c,
    ):
        errors.append("fido_usb.c: missing CFG_TUD_HID_EP_BUFSIZE >= 64 assert")
    if not re.search(
        r"_Static_assert\s*\(\s*TUD_HID_INOUT_DESC_LEN\s*==\s*32u?\b", fido_usb_c
    ):
        errors.append("fido_usb.c: missing TUD_HID_INOUT_DESC_LEN == 32 assert")

    hid_cmake = hid_cmake_path.read_text(encoding="utf-8")
    if not re.search(r"\bREQUIRES\b[^\n]*\bfido\b", hid_cmake):
        errors.append("hid_desc/CMakeLists.txt: must depend on fido")
    fido_cmake = fido_cmake_path.read_text(encoding="utf-8")
    if "fido_ctaphid.c" not in fido_cmake or "fido_usb.c" not in fido_cmake:
        errors.append("fido/CMakeLists.txt: must build both fido_ctaphid.c and fido_usb.c")
    if re.search(r"\bhid_desc\b", strip_c(fido_cmake)):
        errors.append("fido/CMakeLists.txt: must not depend on hid_desc (circular)")
    main_cmake = main_cmake_path.read_text(encoding="utf-8")
    if not re.search(r"\bREQUIRES\b[^\n]*\bfido\b", main_cmake):
        errors.append("main/CMakeLists.txt: must depend on fido")

    main_code = strip_c(main_c_path.read_text(encoding="utf-8"))
    if "fido_usb_tick" not in main_code:
        errors.append("mk32_main.c: main loop must call fido_usb_tick for timeout")

    makefile_raw = makefile_path.read_text(encoding="utf-8")
    if not re.search(r"^test_fido_ctaphid\s*:", makefile_raw, re.MULTILINE):
        errors.append("tests/Makefile: missing test_fido_ctaphid build target")
    if "./test_fido_ctaphid" not in makefile_raw:
        errors.append("tests/Makefile: test_fido_ctaphid must run under make test")
    test_bins_match = re.search(
        r"TEST_BINS\s*=[\s\S]*?(?=\nMBEDTLS_HOST_OK\b)", makefile_raw
    )
    if test_bins_match is None or "test_fido_ctaphid" not in test_bins_match.group(0):
        errors.append("tests/Makefile: test_fido_ctaphid missing from TEST_BINS")
    if not test_c_path.is_file():
        errors.append("tests/test_fido_ctaphid.c: missing host CTAPHID test suite")
    if not re.search(r"^test_fido_usb\s*:", makefile_raw, re.MULTILINE):
        errors.append("tests/Makefile: missing test_fido_usb build target")
    if "./test_fido_usb" not in makefile_raw:
        errors.append("tests/Makefile: test_fido_usb must run under make test")
    if test_bins_match is None or "test_fido_usb" not in test_bins_match.group(0):
        errors.append("tests/Makefile: test_fido_usb missing from TEST_BINS")
    if not test_usb_c_path.is_file():
        errors.append("tests/test_fido_usb.c: missing host glue test suite")
    else:
        usb_test = strip_c(test_usb_c_path.read_text(encoding="utf-8"))
        for stub_name in ("esp_fill_random", "tud_ready", "tud_mounted",
                          "tud_hid_n_ready", "tud_hid_n_report"):
            stub_body = _c_function_body(usb_test, stub_name)
            if stub_body is None or "CHECK(s_critical_depth == 0)" not in stub_body:
                errors.append(
                    f"tests/test_fido_usb.c: {stub_name} stub must assert "
                    "s_critical_depth == 0"
                )
        if "__wrap_fido_ctaphid_handle_packet" not in usb_test:
            errors.append(
                "tests/test_fido_usb.c: missing engine handle_packet depth wrapper"
            )
        if "FIDO_USB_RX_QUEUE_REPORTS + 1u" not in usb_test:
            errors.append(
                "tests/test_fido_usb.c: missing OUT-report ring overflow test"
            )
        if "--wrap=fido_ctaphid_handle_packet" not in makefile_raw:
            errors.append(
                "tests/Makefile: test_fido_usb must link the engine depth wrapper"
            )
    for name in ("README.md", "README_CN.md"):
        doc_path = root / name
        if not doc_path.is_file():
            errors.append(f"FIDO CTAPHID: missing {name}")
            continue
        doc = doc_path.read_text(encoding="utf-8")
        if "status `1`" not in doc or "status `2`" not in doc:
            errors.append(f"{name}: KEEPALIVE statuses must be documented as 1/2")
        if "135" not in doc or "129" not in doc:
            errors.append(f"{name}: TX queue/max response frame counts must be 135/129")
        if "136" in doc:
            errors.append(f"{name}: stale 136-packet TX queue count still documented")
        if "CANCEL" not in doc:
            errors.append(f"{name}: CANCEL semantics must be documented")
        if "32" not in doc or "5 ms" not in doc:
            errors.append(
                f"{name}: 32-report main-loop queue and 5 ms tick latency must be documented"
            )


def check_fido_u2f_invariants(root, errors):
    u2f_dir = root / "components" / "fido_u2f"
    svc_dir = root / "components" / "fido_service"
    fido_dir = root / "components" / "fido"
    display_dir = root / "components" / "display"
    u2f_cmake_path = u2f_dir / "CMakeLists.txt"
    svc_cmake_path = svc_dir / "CMakeLists.txt"
    common_h_path = u2f_dir / "include" / "fido_common.h"
    u2f_h_path = u2f_dir / "include" / "fido_u2f.h"
    u2f_c_path = u2f_dir / "fido_u2f.c"
    store_c_path = u2f_dir / "fido_store.c"
    counter_c_path = u2f_dir / "fido_counter.c"
    keyhandle_c_path = u2f_dir / "fido_keyhandle.c"
    attest_c_path = u2f_dir / "fido_attest.c"
    svc_h_path = svc_dir / "include" / "fido_service.h"
    svc_c_path = svc_dir / "fido_service.c"
    svc_core_h_path = svc_dir / "include" / "fido_service_core.h"
    svc_core_c_path = svc_dir / "fido_service_core.c"
    ctaphid_h_path = fido_dir / "include" / "fido_ctaphid.h"
    ctaphid_c_path = fido_dir / "fido_ctaphid.c"
    usb_h_path = fido_dir / "include" / "fido_usb.h"
    usb_c_path = fido_dir / "fido_usb.c"
    display_h_path = display_dir / "include" / "fido_ui.h"
    display_cmake_path = display_dir / "CMakeLists.txt"
    gui_path = display_dir / "keyboard_gui_fido.c"
    main_c_path = root / "main" / "mk32_main.c"
    main_cmake_path = root / "main" / "CMakeLists.txt"
    makefile_path = root / "tests" / "Makefile"
    mbedtls_cfg_path = root / "tests" / "mbedtls_host_config.h"

    required_paths = (
        ("fido_u2f/CMakeLists.txt", u2f_cmake_path),
        ("fido_service/CMakeLists.txt", svc_cmake_path),
        ("fido_common.h", common_h_path),
        ("fido_u2f.h", u2f_h_path),
        ("fido_u2f.c", u2f_c_path),
        ("fido_store.c", store_c_path),
        ("fido_counter.c", counter_c_path),
        ("fido_keyhandle.c", keyhandle_c_path),
        ("fido_attest.c", attest_c_path),
        ("fido_service.h", svc_h_path),
        ("fido_service.c", svc_c_path),
        ("fido_service_core.h", svc_core_h_path),
        ("fido_service_core.c", svc_core_c_path),
        ("fido_ctaphid.h", ctaphid_h_path),
        ("fido_ctaphid.c", ctaphid_c_path),
        ("fido_usb.h", usb_h_path),
        ("fido_usb.c", usb_c_path),
        ("fido_ui.h", display_h_path),
        ("display/CMakeLists.txt", display_cmake_path),
        ("keyboard_gui_fido.c", gui_path),
        ("mk32_main.c", main_c_path),
        ("main/CMakeLists.txt", main_cmake_path),
        ("tests/Makefile", makefile_path),
        ("tests/mbedtls_host_config.h", mbedtls_cfg_path),
    )
    missing = False
    for label, path in required_paths:
        if not path.is_file():
            errors.append(f"FIDO U2F: missing {label}")
            missing = True
    if missing:
        return

    common_h = common_h_path.read_text(encoding="utf-8")
    u2f_h = u2f_h_path.read_text(encoding="utf-8")
    u2f_c = strip_c(u2f_c_path.read_text(encoding="utf-8"))
    store_c = strip_c(store_c_path.read_text(encoding="utf-8"))
    counter_c = strip_c(counter_c_path.read_text(encoding="utf-8"))
    keyhandle_raw = keyhandle_c_path.read_text(encoding="utf-8")
    keyhandle_c = strip_c(keyhandle_raw)
    attest_raw = attest_c_path.read_text(encoding="utf-8")
    attest_c = strip_c(attest_raw)
    svc_h = svc_h_path.read_text(encoding="utf-8")
    svc_c_raw = svc_c_path.read_text(encoding="utf-8")
    svc_c = strip_c(svc_c_raw)
    svc_core_h = strip_c(svc_core_h_path.read_text(encoding="utf-8"))
    svc_core_raw = svc_core_c_path.read_text(encoding="utf-8")
    svc_core_c = strip_c(svc_core_raw)
    ctaphid_h = strip_c(ctaphid_h_path.read_text(encoding="utf-8"))
    ctaphid_c = strip_c(ctaphid_c_path.read_text(encoding="utf-8"))
    usb_h = strip_c(usb_h_path.read_text(encoding="utf-8"))
    usb_c = strip_c(usb_c_path.read_text(encoding="utf-8"))
    display_h = display_h_path.read_text(encoding="utf-8")
    gui_c = strip_c(gui_path.read_text(encoding="utf-8"))
    main_c = strip_c(main_c_path.read_text(encoding="utf-8"))
    makefile_raw = makefile_path.read_text(encoding="utf-8")
    mbedtls_cfg = mbedtls_cfg_path.read_text(encoding="utf-8")

    # Pure engine must stay host-testable: only mbedTLS/standard headers and
    # no ESP-IDF/TinyUSB/LVGL/NVS/FreeRTOS dependencies in includes or CMake.
    forbidden_engine_inc = (
        "tinyusb", "tusb.h", "esp_", "freertos", "nvs", "lvgl", "driver/",
        "hal_", "soc/", "sdkconfig", "display", "fido_service",
    )
    for path in sorted(u2f_dir.rglob("*")):
        if path.suffix not in (".c", ".h"):
            continue
        raw = path.read_text(encoding="utf-8")
        for inc in re.findall(r"#\s*include\s*[<\"]([^>\"]+)[>\"]", raw):
            lower = inc.lower()
            if any(token in lower for token in forbidden_engine_inc):
                errors.append(
                    f"{path.relative_to(root)}: pure U2F engine must not include "
                    f"TinyUSB/ESP-IDF/LVGL/NVS header {inc!r}"
                )
    u2f_cmake = u2f_cmake_path.read_text(encoding="utf-8")
    for src in ("fido_common.c", "fido_crypto.c", "fido_keyhandle.c",
                "fido_attest.c", "fido_counter.c", "fido_store.c",
                "fido_u2f.c"):
        if src not in u2f_cmake:
            errors.append(f"fido_u2f/CMakeLists.txt: missing source {src}")
    if not re.search(r"\bREQUIRES\b[^\n]*\bmbedtls\b", u2f_cmake):
        errors.append("fido_u2f/CMakeLists.txt: must require mbedtls")
    for token in ("tinyusb", "nvs_flash", "freeertos", "freertos", "display",
                  "fido_service", "lvgl"):
        if token in u2f_cmake.lower():
            errors.append(
                f"fido_u2f/CMakeLists.txt: pure engine must not depend on {token}"
            )

    # Protocol/storage/crypto constants and bounds.
    constant_patterns = (
        (r"#\s*define\s+FIDO_U2F_MAX_APDU\s+1024u?\b", "APDU bound 1024"),
        (r"#\s*define\s+FIDO_U2F_MAX_RESPONSE\s+1024u?\b", "response bound 1024"),
        (r"#\s*define\s+FIDO_KEY_HANDLE_SIZE\s+64u?\b", "64-byte key handle"),
        (r"#\s*define\s+FIDO_ATT_KEY_SIZE\s+64u?\b", "64-byte wrapped attestation key"),
        (r"#\s*define\s+FIDO_ATT_CERT_MAX\s+640u?\b", "attestation cert cap 640"),
        (r"#\s*define\s+FIDO_META_SIZE\s+44u?\b", "44-byte meta"),
        (r"#\s*define\s+FIDO_CTR_SIZE\s+12u?\b", "12-byte ctr"),
        (r"#\s*define\s+FIDO_CTR_WINDOW\s+256u?\b", "counter window 256"),
        (r"#\s*define\s+FIDO_CTR_MAX_BOUND\s+0xFFFFFF00u?\b", "max counter bound 0xFFFFFF00"),
        (r"#\s*define\s+FIDO_KEYHANDLE_MAGIC_0\s+0x46u\b", "key handle magic 'F'"),
        (r"#\s*define\s+FIDO_KEYHANDLE_MAGIC_1\s+0x4Bu\b", "key handle magic 'K'"),
        (r"#\s*define\s+FIDO_KEYHANDLE_VERSION\s+1u\b", "key handle version 1"),
        (r"#\s*define\s+FIDO_KEYHANDLE_FLAG_UP_REQUIRED\s+0x01u\b", "UP-required flag"),
        (r"#\s*define\s+FIDO_KEYHANDLE_NONCE_SIZE\s+12u\b", "12-byte GCM nonce"),
        (r"#\s*define\s+FIDO_KEYHANDLE_CIPHERTEXT_OFFSET\s+16u\b", "ciphertext offset 16"),
        (r"#\s*define\s+FIDO_KEYHANDLE_TAG_OFFSET\s+48u\b", "tag offset 48"),
        (r"#\s*define\s+FIDO_ATTKEY_MAGIC_0\s+0x46u\b", "attestation blob magic 'F'"),
        (r"#\s*define\s+FIDO_ATTKEY_MAGIC_1\s+0x41u\b", "attestation blob magic 'A'"),
        (r"#\s*define\s+FIDO_ATTKEY_VERSION\s+1u\b", "attestation blob version 1"),
        (r"#\s*define\s+FIDO_META_MAGIC_0\s+0x46u\b", "meta magic 'F'"),
        (r"#\s*define\s+FIDO_META_MAGIC_1\s+0x49u\b", "meta magic 'I'"),
        (r"#\s*define\s+FIDO_META_MAGIC_2\s+0x44u\b", "meta magic 'D'"),
        (r"#\s*define\s+FIDO_META_MAGIC_3\s+0x4Du\b", "meta magic 'M'"),
        (r"#\s*define\s+FIDO_CTR_MAGIC_0\s+0x46u\b", "ctr magic 'F'"),
        (r"#\s*define\s+FIDO_CTR_MAGIC_1\s+0x43u\b", "ctr magic 'C'"),
        (r"#\s*define\s+FIDO_CTR_MAGIC_2\s+0x54u\b", "ctr magic 'T'"),
        (r"#\s*define\s+FIDO_CTR_MAGIC_3\s+0x52u\b", "ctr magic 'R'"),
        (r'#\s*define\s+FIDO_NVS_NAMESPACE\s+"fido"', "NVS namespace fido"),
        (r'#\s*define\s+FIDO_NVS_KEY_META\s+"meta"', "NVS key meta"),
        (r'#\s*define\s+FIDO_NVS_KEY_CTR\s+"ctr"', "NVS key ctr"),
        (r'#\s*define\s+FIDO_NVS_KEY_ATT_KEY\s+"att_key"', "NVS key att_key"),
        (r'#\s*define\s+FIDO_NVS_KEY_ATT_CERT\s+"att_cert"', "NVS key att_cert"),
        (r'#\s*define\s+FIDO_ATT_SUBJECT\s+"O=ESP32 Keyboard,CN=ESP32-S3 FIDO U2F Attestation"',
         "fixed attestation subject"),
        (r'#\s*define\s+FIDO_ATT_SUBJECT_DN\s+"O=ESP32 Keyboard, CN=ESP32-S3 FIDO U2F Attestation"',
         "fixed attestation rendered DN"),
        (r'#\s*define\s+FIDO_ATT_VALID_FROM\s+"20260101000000"', "fixed validity start"),
        (r'#\s*define\s+FIDO_ATT_VALID_TO\s+"20460101000000"', "fixed validity end"),
        (r"#\s*define\s+FIDO_U2F_P1_CHECK_ONLY\s+0x07u\b", "check-only P1 0x07"),
        (r"#\s*define\s+FIDO_U2F_P1_AUTHENTICATE\s+0x03u\b", "auth P1 0x03"),
        (r"#\s*define\s+FIDO_U2F_P1_DONT_ENFORCE_UP\s+0x08u\b", "dont-enforce-UP P1 0x08"),
        (r"#\s*define\s+FIDO_U2F_SW_NO_ERROR\s+0x9000u\b", "SW 0x9000"),
        (r"#\s*define\s+FIDO_U2F_SW_CONDITIONS_NOT_SATISFIED\s+0x6985u\b", "SW 0x6985"),
        (r"#\s*define\s+FIDO_U2F_SW_WRONG_DATA\s+0x6A80u\b", "SW 0x6A80"),
        (r"#\s*define\s+FIDO_U2F_SW_WRONG_P1P2\s+0x6B00u\b", "SW 0x6B00"),
        (r"#\s*define\s+FIDO_U2F_SW_INS_NOT_SUPPORTED\s+0x6D00u\b", "SW 0x6D00"),
        (r"#\s*define\s+FIDO_U2F_SW_CLA_NOT_SUPPORTED\s+0x6E00u\b", "SW 0x6E00"),
        (r"#\s*define\s+FIDO_U2F_SW_WRONG_LENGTH\s+0x6700u\b", "SW 0x6700"),
        (r"#\s*define\s+FIDO_U2F_SW_INTERNAL_ERROR\s+0x6F00u\b", "SW 0x6F00"),
    )
    for pattern, desc in constant_patterns:
        if not re.search(pattern, common_h):
            errors.append(f"fido_common.h: missing {desc}")

    if not re.search(r'#\s*define\s+FIDO_KH_LABEL\s+"fido-kh-v1"', keyhandle_raw):
        errors.append("fido_keyhandle.c: missing key-handle HMAC label fido-kh-v1")
    if not re.search(r'#\s*define\s+FIDO_ATT_LABEL\s+"fido-att-v1"', attest_raw):
        errors.append("fido_attest.c: missing attestation HMAC label fido-att-v1")
    unwrap_body = _c_function_body(keyhandle_c, "fido_keyhandle_unwrap")
    if unwrap_body is None or "fido_keyhandle" not in keyhandle_c:
        errors.append("fido_keyhandle.c: missing key-handle unwrap")
    else:
        for token in ("FIDO_KEYHANDLE_MAGIC_0", "FIDO_KEYHANDLE_MAGIC_1",
                      "FIDO_KEYHANDLE_VERSION", "FIDO_KEYHANDLE_FLAG_UP_REQUIRED",
                      "fido_ec_validate_scalar", "fido_zeroize"):
            if token not in unwrap_body:
                errors.append(f"fido_keyhandle.c: unwrap must enforce {token}")

    # U2F engine command/presence policy and response layout.
    start_body = _c_function_body(u2f_c, "fido_u2f_start")
    version_body = _c_function_body(u2f_c, "handle_version")
    auth_body = _c_function_body(u2f_c, "handle_authenticate")
    confirm_body = _c_function_body(u2f_c, "fido_u2f_confirm")
    confirm_login_body = _c_function_body(u2f_c, "confirm_login")
    confirm_reg_body = _c_function_body(u2f_c, "confirm_register")
    for name, body in (("fido_u2f_start", start_body),
                       ("handle_version", version_body),
                       ("handle_authenticate", auth_body),
                       ("fido_u2f_confirm", confirm_body),
                       ("confirm_login", confirm_login_body),
                       ("confirm_register", confirm_reg_body)):
        if body is None:
            errors.append(f"fido_u2f.c: missing {name}")
    if start_body is not None:
        for token in ("apdu_len > FIDO_U2F_MAX_APDU",
                      "FIDO_U2F_SW_CLA_NOT_SUPPORTED",
                      "FIDO_U2F_SW_INS_NOT_SUPPORTED",
                      "parse_apdu_lengths", "handle_version", "handle_register",
                      "handle_authenticate"):
            if token not in start_body:
                errors.append(f"fido_u2f.c: start missing {token}")
        if "handle_version(session, p1, p2, data_len)" not in start_body:
            errors.append("fido_u2f.c: start must dispatch VERSION before policy")
    if version_body is not None:
        if "FIDO_U2F_VERSION_STRING" not in version_body or \
                "set_sw_success" not in version_body:
            errors.append("fido_u2f.c: VERSION response must be U2F_V2/0x9000")
    if auth_body is not None:
        for token in ("FIDO_U2F_P1_DONT_ENFORCE_UP",
                      "FIDO_U2F_SW_WRONG_P1P2", "FIDO_U2F_P1_CHECK_ONLY",
                      "FIDO_U2F_SW_CONDITIONS_NOT_SATISFIED",
                      "FIDO_U2F_SW_WRONG_DATA", "FIDO_U2F_SW_INTERNAL_ERROR"):
            if token not in auth_body:
                errors.append(f"fido_u2f.c: authenticate policy missing {token}")
        # storage/identity check, then disabled policy, then check-only
        # unwrap; disabled check-only must return uniform 0x6985 without
        # decrypting/unwrapping the key handle.
        storage_pos = auth_body.find("if (!ctx->storage_ok")
        enabled_pos = auth_body.find("if (!ctx->enabled)")
        check_only_pos = auth_body.find("if (p1 == FIDO_U2F_P1_CHECK_ONLY)")
        unwrap_pos = auth_body.find("unwrap_key_handle(ctx, app_hash, handle)", check_only_pos + 1)
        if storage_pos < 0 or enabled_pos < 0 or check_only_pos < 0 or unwrap_pos < 0 or \
                not (storage_pos < enabled_pos < check_only_pos < unwrap_pos):
            errors.append("fido_u2f.c: authenticate must order storage, disabled, "
                          "check-only then unwrap (uniform disabled 0x6985)")
        disabled_part = auth_body[enabled_pos:check_only_pos]
        if "FIDO_U2F_SW_CONDITIONS_NOT_SATISFIED" not in disabled_part:
            errors.append("fido_u2f.c: disabled authenticate/check-only must return 0x6985")
    if confirm_body is not None:
        if "up != FIDO_U2F_UP_CONFIRMED" not in confirm_body or \
                "FIDO_U2F_SW_CONDITIONS_NOT_SATISFIED" not in confirm_body:
            errors.append("fido_u2f.c: non-confirmed presence must return 0x6985")
    if confirm_login_body is not None:
        for token in ("ctx->counter_next", "fido_ecdsa_sign_digest",
                      "fido_keyhandle_unwrap", "FIDO_U2F_SW_WRONG_DATA",
                      "FIDO_U2F_SW_INTERNAL_ERROR"):
            if token not in confirm_login_body:
                errors.append(f"fido_u2f.c: AUTHENTICATE confirm missing {token}")
    if confirm_reg_body is not None:
        for token in ("fido_ec_keygen", "fido_keyhandle_wrap",
                      "fido_attest_unwrap_key", "fido_ecdsa_sign_digest",
                      "session->response[off++] = 0x05u",
                      "FIDO_P256_PUBKEY_SIZE", "FIDO_KEY_HANDLE_SIZE",
                      "FIDO_U2F_MAX_RESPONSE"):
            if token not in confirm_reg_body:
                errors.append(f"fido_u2f.c: REGISTER confirm missing {token}")
    if len(re.findall(r"ctx->counter_next\s*\(", u2f_c)) != 1:
        errors.append("fido_u2f.c: counter_next must be called only in confirmed AUTHENTICATE")
    if "fido_u2f_openssh_app_hash" not in u2f_c or "ssh_application" not in u2f_c:
        errors.append("fido_u2f.c: missing OpenSSH ssh: app hash helper")
    if "fido_zeroize(session, sizeof(*session))" not in _c_function_body(u2f_c, "fido_u2f_session_zeroize"):
        errors.append("fido_u2f.c: session zeroize must wipe the whole session")

    # Attestation compile-time requirements + fixed field validation.
    for macro in ("MBEDTLS_X509_CRT_WRITE_C", "MBEDTLS_X509_CREATE_C",
                  "MBEDTLS_ASN1_WRITE_C", "MBEDTLS_PK_WRITE_C"):
        if not re.search(
                r"#\s*ifndef\s+" + macro + r"\s*\n\s*#\s*error", attest_raw):
            errors.append(f"fido_attest.c: missing compile-time #error guard for {macro}")
    create_body = _c_function_body(attest_c, "fido_attest_create_identity")
    validate_body = _c_function_definition_body(attest_c, "fido_attest_validate")
    if create_body is None or "fido_attest_validate(" not in create_body:
        errors.append("fido_attest.c: create_identity must self-validate generated cert")
    if validate_body is None:
        errors.append("fido_attest.c: missing fido_attest_validate")
    else:
        for token in ("crt.version != 3", "FIDO_ATT_SUBJECT_DN",
                      "validity_matches(&crt.valid_from, 2026, 1, 1)",
                      "validity_matches(&crt.valid_to, 2046, 1, 1)",
                      "MBEDTLS_X509_KU_DIGITAL_SIGNATURE",
                      "ca_istrue", "FIDO_ATT_CERT_MAX", "mbedtls_pk_verify"):
            if token not in validate_body:
                errors.append(f"fido_attest.c: validation missing {token}")
    if create_body is not None:
        for token in ("fido_rng_bytes", "mbedtls_ecp_gen_key",
                      "mbedtls_x509write_crt_der", "fido_attest_wrap_key",
                      "FIDO_ATT_SUBJECT", "MBEDTLS_X509_KU_DIGITAL_SIGNATURE",
                      "calloc(1u, scratch_size)", "fido_zeroize(scratch, scratch_size)",
                      "free(scratch)"):
            if token not in create_body:
                errors.append(f"fido_attest.c: creation missing {token}")

    # Store first-init ordering, fail-closed validation, reset scope.
    first_init_body = _c_function_body(store_c, "first_init")
    if first_init_body is None:
        errors.append("fido_store.c: missing first_init")
    else:
        order_tokens = ("FIDO_NVS_KEY_ATT_KEY", "FIDO_NVS_KEY_ATT_CERT",
                        "FIDO_NVS_KEY_CTR", "FIDO_NVS_KEY_META")
        positions = [first_init_body.find(token) for token in order_tokens]
        if any(pos < 0 for pos in positions) or positions != sorted(positions):
            errors.append(
                "fido_store.c: first_init must commit att_key, att_cert, ctr "
                "then meta last"
            )
        if first_init_body.count("store_write_commit(") != 4:
            errors.append("fido_store.c: first_init must commit all four blobs")
        if "calloc(1u, sizeof(*scratch))" not in first_init_body or \
                "free(scratch)" not in first_init_body or \
                "fido_zeroize(scratch, sizeof(*scratch))" not in first_init_body:
            errors.append("fido_store.c: first_init scratch must be heap-allocated, "
                          "zeroized and freed (main/worker stack offload)")
    store_init_body = _c_function_body(store_c, "fido_store_init")
    if store_init_body is None:
        errors.append("fido_store.c: missing fido_store_init")
    else:
        for token in ("FIDO_ERR_NOT_FOUND", "first_init", "decode_meta",
                      "decode_ctr", "fido_attest_validate",
                      "fido_counter_load", "fido_zeroize"):
            if token not in store_init_body:
                errors.append(f"fido_store.c: init missing {token}")
        if "store_write_commit" in store_init_body or "fido_attest_create_identity" in store_init_body:
            errors.append("fido_store.c: initialized load path must not regenerate/write")
        if "calloc(1u, sizeof(*scratch))" not in store_init_body or \
                "free(scratch)" not in store_init_body:
            errors.append("fido_store.c: init scratch must be heap-allocated/freed")
    set_enabled_body = _c_function_body(store_c, "fido_store_set_enabled")
    if set_enabled_body is None or "FIDO_NVS_KEY_META" not in set_enabled_body or \
            "store_write_commit" not in set_enabled_body:
        errors.append("fido_store.c: set_enabled must persist meta via commit")
    reset_body = _c_function_body(store_c, "fido_store_reset")
    if reset_body is None or "erase_all" not in reset_body or "commit" not in reset_body:
        errors.append("fido_store.c: reset must erase_all + commit")
    if "nvs_flash_erase" in store_c or "partition" in store_c:
        errors.append("fido_store.c: reset must only erase fido namespace")
    counter_next_body = _c_function_body(store_c, "fido_store_counter_next")
    if counter_next_body is None or "fido_counter_next" not in counter_next_body:
        errors.append("fido_store.c: missing counter_next wiring")
    else:
        if "storage_ok = false" not in counter_next_body:
            errors.append("fido_store.c: counter failure must fail closed")
    counter_next_pure = _c_function_body(counter_c, "fido_counter_next")
    if counter_next_pure is None:
        errors.append("fido_counter.c: missing fido_counter_next")
    else:
        for token in ("FIDO_CTR_WINDOW", "FIDO_CTR_MAX_BOUND",
                      "FIDO_ERR_EXHAUSTED", "commit"):
            if token not in counter_next_pure:
                errors.append(f"fido_counter.c: counter policy missing {token}")
    if counter_c.count("FIDO_CTR_MAX_BOUND") < 2 or "FIDO_CTR_WINDOW == 256u" not in counter_c:
        errors.append("fido_counter.c: missing static assert/guard for 256/max bound")

    # Firmware glue: NVS adapter, UI backend, deferred worker, cancel/epoch.
    svc_cmake = svc_cmake_path.read_text(encoding="utf-8")
    for dep in ("fido", "fido_u2f", "fido_ctap2", "display", "mbedtls",
                "nvs_flash", "freertos"):
        if not re.search(r"\bREQUIRES\b[^\n]*\b" + dep + r"\b", svc_cmake):
            errors.append(f"fido_service/CMakeLists.txt: missing REQUIRES {dep}")
    if "fido_service.c" not in svc_cmake:
        errors.append("fido_service/CMakeLists.txt: missing fido_service.c")
    if "fido_service_core.c" not in svc_cmake:
        errors.append("fido_service/CMakeLists.txt: missing fido_service_core.c")
    ct2_cmake_path = root / "components" / "fido_ctap2" / "CMakeLists.txt"
    ct2_cmake = ct2_cmake_path.read_text(encoding="utf-8") if ct2_cmake_path.is_file() else ""
    for cmake_name, cmake_text in (("fido_service/CMakeLists.txt", svc_cmake),
                                   ("fido_u2f/CMakeLists.txt", u2f_cmake),
                                   ("fido_ctap2/CMakeLists.txt", ct2_cmake)):
        if "-Wframe-larger-than=2048" not in cmake_text:
            errors.append(
                f"{cmake_name}: missing -Wframe-larger-than=2048 stack frame guard"
            )
    for inc in re.findall(r"#\s*include\s*[<\"]([^>\"]+)[>\"]", svc_core_raw):
        if any(tok in inc.lower() for tok in (
                "esp_", "freertos", "nvs", "lvgl", "tinyusb", "fido_usb", "fido_ui")):
            errors.append(
                f"fido_service_core.c: orchestration core must stay pure/host-testable, "
                f"unexpected include {inc!r}"
            )
    stack_match = re.search(
        r"#\s*define\s+FIDO_SERVICE_WORKER_STACK_SIZE\s+(\d+)u?\b", svc_core_h
    )
    if stack_match is None or int(stack_match.group(1)) < 12288:
        errors.append("fido_service_core.h: worker stack must be >= 12288 bytes")
    if "FIDO_SERVICE_WORKER_STACK_SIZE >= 12288u" not in svc_core_c:
        errors.append("fido_service_core.c: missing compile-time worker stack minimum")
    for macro, value in (("FIDO_SERVICE_KEEPALIVE_INTERVAL_US", "100000u"),
                         ("FIDO_SERVICE_CANCEL_WAIT_SLICES", "50u"),
                         ("FIDO_SERVICE_MAX_REQUEST", "FIDO_CTAP2_MAX_REQUEST"),
                         ("FIDO_SERVICE_MAX_RESPONSE", "FIDO_CTAP2_MAX_RESPONSE")):
        if not re.search(r"#\s*define\s+" + macro + r"\s+" + value + r"\b", svc_core_h):
            errors.append(f"fido_service_core.h: missing/incorrect constant {macro} {value}")
    for token in ("fido_store_init(", "fido_store_reset(", "fido_store_set_enabled(",
                  "fido_store_counter_next(", "fido_u2f_start(", "fido_u2f_confirm(",
                  "fido_u2f_session_zeroize(", "fido_ctap2_start(",
                  "fido_ctap2_confirm(", "fido_ctap2_session_zeroize(",
                  "FIDO_CTAPHID_HANDLER_DEFER",
                  "FIDO_CTAPHID_STATUS_UP_NEEDED", "FIDO_SERVICE_CANCEL_WAIT_SLICES",
                  "FIDO_SERVICE_KEEPALIVE_INTERVAL_US"):
        if token not in svc_core_c:
            errors.append(f"fido_service_core.c: missing orchestration operation {token}")

    display_cmake = display_cmake_path.read_text(encoding="utf-8")
    if re.search(r"\b(?:fido_u2f|fido_service)\b", display_cmake) or \
            re.search(r"\bREQUIRES\b[^\n]*\bfido\b", display_cmake):
        errors.append("display/CMakeLists.txt: display must not depend on FIDO backend components")
    main_cmake = main_cmake_path.read_text(encoding="utf-8")
    if not re.search(r"\bREQUIRES\b[^\n]*\bfido_service\b", main_cmake):
        errors.append("main/CMakeLists.txt: must require fido_service")
    if "fido_service_init" not in svc_h or "fido_service_attach_usb" not in svc_h:
        errors.append("fido_service.h: missing init/attach declarations")
    for marker in ("1. nvs_flash_init()", "2. fido_service_init()", "3. fido_usb_init()",
                   "4. fido_service_attach_usb()", "5. enable_usb_hid()"):
        if marker not in svc_h:
            errors.append(f"fido_service.h: boot-order contract missing {marker}")

    if "fido_ui_register_backend(&s_backend_ops)" not in svc_c:
        errors.append("fido_service.c: must register fido_ui backend")
    if svc_c.count("nvs_open(FIDO_NVS_NAMESPACE") != 1:
        errors.append("fido_service.c: must open only the fido NVS namespace (once)")
    for forbidden in ("nvs_flash_erase", "nvs_erase_key", "partition_erase",
                      "keyboard_gui_fido_reset"):
        if forbidden in svc_c:
            errors.append(f"fido_service.c: forbidden storage/UI call {forbidden}")
    heavy_glue = re.findall(
        r"\b(?:fido_store_\w+|fido_attest_\w+|mbedtls_\w+|"
        r"fido_u2f_(?:start|confirm|session_\w+)\w*)\s*\(",
        svc_c,
    )
    if heavy_glue:
        errors.append(
            "fido_service.c: glue must not call store/crypto/X.509 directly "
            f"({sorted(set(heavy_glue))})"
        )
    worker_task = _c_function_body(svc_c, "fido_service_worker_task")
    if worker_task is None:
        errors.append("fido_service.c: missing worker task")
    else:
        for token in ("nvs_open(FIDO_NVS_NAMESPACE", "fido_service_core_worker_store_init",
                      "xSemaphoreGive(s_init_sem)", "ulTaskNotifyTake(pdTRUE, portMAX_DELAY)",
                      "fido_service_core_worker_run_pending"):
            if token not in worker_task:
                errors.append(f"fido_service.c: worker task missing {token}")
        init_pos = worker_task.find("fido_service_core_worker_store_init")
        give_pos = worker_task.find("xSemaphoreGive(s_init_sem)")
        loop_pos = worker_task.find("ulTaskNotifyTake(pdTRUE, portMAX_DELAY)")
        if min(init_pos, give_pos, loop_pos) < 0 or not (init_pos < give_pos < loop_pos):
            errors.append("fido_service.c: worker must init store, signal init, then loop")
    for call in ("fido_service_core_worker_store_init",
                 "fido_service_core_worker_run_pending"):
        if svc_c.count(call + "(") != 1:
            errors.append(f"fido_service.c: {call} must appear only in worker task")
        if worker_task is None or call + "(" not in worker_task:
            errors.append(f"fido_service.c: {call} must run on worker task")
    prompt_ui_cb = _c_function_body(svc_c, "service_prompt_ui_cb")
    prompt_req_glue = _c_function_body(svc_c, "service_prompt_request")
    if prompt_ui_cb is None or prompt_req_glue is None:
        errors.append("fido_service.c: missing prompt bridge callbacks")
    else:
        if "(uint32_t)(uintptr_t)ctx" not in prompt_ui_cb or \
                "s_prompt_done" not in prompt_ui_cb or \
                "done(done_ctx, token" not in prompt_ui_cb:
            errors.append("fido_service.c: prompt UI callback must decode immutable "
                          "token from ctx and call core done callback")
        if "(void *)(uintptr_t)token" not in prompt_req_glue or \
                "s_prompt_done = done" not in prompt_req_glue:
            errors.append("fido_service.c: prompt request must pass token as callback ctx")
        if "s_prompt_bridges" in svc_c or "fido_prompt_bridge_t" in svc_c:
            errors.append("fido_service.c: prompt callback must not reuse a mutable "
                          "token bridge slot")
    store_init_body = _c_function_body(svc_core_c, "fido_service_core_worker_store_init")
    if store_init_body is None:
        errors.append("fido_service_core.c: missing worker_store_init")
    else:
        p_init = store_init_body.find("core_publish_initializing(core)")
        p_store = store_init_body.find("fido_store_init(")
        p_pub = store_init_body.find("core_publish_store_status(")
        if min(p_init, p_store, p_pub) < 0 or not (p_init < p_store < p_pub):
            errors.append("fido_service_core.c: store init must publish initializing, "
                          "run store init, then publish result")
    status_body = _c_function_body(svc_c, "backend_get_status")
    if status_body is None:
        errors.append("fido_service.c: missing backend_get_status")
    else:
        for pattern in (
            r"status->enabled\s*=\s*snap\.enabled",
            r"status->initializing\s*=\s*snap\.lifecycle\s*==\s*FIDO_SERVICE_INITIALIZING",
            r"status->storage_ok\s*=\s*snap\.storage_ok",
            r"status->ctap2_supported\s*=\s*true",
            r"status->ctap2_enabled\s*=\s*snap\.enabled",
            r"status->pin_supported\s*=\s*false",
            r"status->pin_set\s*=\s*false",
            r"status->pin_locked\s*=\s*false",
            r"status->keys_non_resident\s*=\s*true",
            r"status->resident_key_count\s*=\s*0u?",
            r"status->signature_counter\s*=\s*snap\.signature_counter",
        ):
            if not re.search(pattern, status_body):
                errors.append(f"fido_service.c: status backend missing {pattern}")
    wait_body = _c_function_body(svc_c, "service_wait_for_event")
    if wait_body is None or \
            "ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(timeout_ms))" not in wait_body:
        errors.append("fido_service.c: wait_for_event must block on task notification")
    control_wait = _c_function_body(svc_c, "wait_for_control_job")
    if control_wait is None:
        errors.append("fido_service.c: missing wait_for_control_job")
    else:
        for token in ("fido_service_core_reset_completed", "fido_service_core_enable_completed",
                      "FIDO_SERVICE_JOB_WAIT_SLICES", "xSemaphoreTake(s_job_sem",
                      "FIDO_SERVICE_JOB_WAIT_SLICE_MS"):
            if token not in control_wait:
                errors.append(f"fido_service.c: bounded control wait missing {token}")
    reset_glue = _c_function_body(svc_c, "backend_reset_credentials")
    if reset_glue is None:
        errors.append("fido_service.c: missing backend_reset_credentials")
    else:
        for token in ("xSemaphoreTake(s_control_mutex", "fido_service_core_request_reset",
                      "wait_for_control_job(seq, true", "xSemaphoreGive(s_control_mutex",
                      "ESP_ERR_TIMEOUT", "ESP_FAIL"):
            if token not in reset_glue:
                errors.append(f"fido_service.c: reset glue missing {token}")
        for forbidden in ("fido_store_", "fido_attest_", "mbedtls_", "fido_usb_reset",
                          "fido_ui_prompt_cancel", "xTaskCreate"):
            if forbidden in reset_glue:
                errors.append(f"fido_service.c: reset glue must not call {forbidden}")
    set_enabled_glue = _c_function_body(svc_c, "backend_set_enabled")
    if set_enabled_glue is None:
        errors.append("fido_service.c: missing backend_set_enabled")
    else:
        for token in ("xSemaphoreTake(s_control_mutex", "fido_service_core_request_enable",
                      "wait_for_control_job(seq, false", "ESP_ERR_TIMEOUT"):
            if token not in set_enabled_glue:
                errors.append(f"fido_service.c: enable glue missing {token}")
        for forbidden in ("fido_store_", "fido_attest_", "mbedtls_"):
            if forbidden in set_enabled_glue:
                errors.append(f"fido_service.c: enable glue must not call {forbidden}")
    core_reset_req = _c_function_body(svc_core_c, "fido_service_core_request_reset")
    if core_reset_req is None:
        errors.append("fido_service_core.c: missing request_reset")
    else:
        seq = ("reset_pending_seq", "state_epoch", "prompt_cancel", "usb_reset",
               "wake_worker")
        pos = [core_reset_req.find(tok) for tok in seq]
        if any(p < 0 for p in pos) or pos != sorted(pos):
            errors.append("fido_service_core.c: reset request must enqueue, bump epoch, "
                          "cancel prompt, reset USB and wake worker")
        for forbidden in ("wait_for_event", "fido_store_", "fido_u2f_", "xSemaphore"):
            if forbidden in core_reset_req:
                errors.append(f"fido_service_core.c: reset request must stay non-blocking "
                              f"(found {forbidden})")
    core_enable_req = _c_function_body(svc_core_c, "fido_service_core_request_enable")
    if core_enable_req is None:
        errors.append("fido_service_core.c: missing request_enable")
    else:
        for token in ("enable_pending_seq", "wake_worker"):
            if token not in core_enable_req:
                errors.append(f"fido_service_core.c: enable request missing {token}")
        for forbidden in ("wait_for_event", "fido_store_", "fido_u2f_", "xSemaphore"):
            if forbidden in core_enable_req:
                errors.append(f"fido_service_core.c: enable request must stay non-blocking "
                              f"(found {forbidden})")
    core_perform_reset = _c_function_body(svc_core_c, "core_worker_perform_reset")
    if core_perform_reset is None:
        errors.append("fido_service_core.c: missing worker reset")
    else:
        p_reset = core_perform_reset.find("fido_store_reset(")
        p_init = core_perform_reset.find("fido_store_init(")
        if min(p_reset, p_init) < 0 or not (p_reset < p_init):
            errors.append("fido_service_core.c: worker reset must erase then re-init store")
    core_perform_enable = _c_function_body(svc_core_c, "core_worker_perform_enable")
    if core_perform_enable is None or "fido_store_set_enabled(" not in core_perform_enable:
        errors.append("fido_service_core.c: worker enable must persist store enabled flag")
    run_pending = _c_function_body(svc_core_c, "fido_service_core_worker_run_pending")
    if run_pending is None:
        errors.append("fido_service_core.c: missing worker_run_pending")
    else:
        p_lead = run_pending.find("core_worker_perform_reset")
        p_req = run_pending.find("core_worker_process_request")
        p_enable = run_pending.find("core_worker_perform_enable")
        if min(p_lead, p_req, p_enable) < 0 or not (p_lead < p_req < p_enable):
            errors.append("fido_service_core.c: worker must serialize reset before "
                          "request processing, then enable jobs")
        for token in ("reset_result", "reset_done_seq", "enable_result",
                      "enable_done_seq", "job_done"):
            if token not in run_pending:
                errors.append(f"fido_service_core.c: worker job completion missing {token}")
    handler_body = _c_function_body(svc_c, "fido_service_ctaphid_handler")
    if handler_body is None:
        errors.append("fido_service.c: missing CTAPHID handler")
    else:
        if "fido_service_core_handle_ctaphid" not in handler_body or \
                "s_worker_task == NULL" not in handler_body:
            errors.append("fido_service.c: handler must delegate to pure core")
        for forbidden in ("wait_for_event", "fido_store_", "fido_attest_", "fido_u2f_",
                          "prompt_request", "xSemaphore"):
            if forbidden in handler_body:
                errors.append("fido_service.c: handler must not block or touch store/crypto "
                              f"(found {forbidden})")
    core_handler = _c_function_body(svc_core_c, "fido_service_core_handle_ctaphid")
    if core_handler is None:
        errors.append("fido_service_core.c: missing CTAPHID handler")
    else:
        for token in ("cmd != FIDO_CTAPHID_CMD_MSG",
                      "FIDO_CTAPHID_CMD_CBOR",
                      "FIDO_CTAPHID_ERR_INVALID_COMMAND",
                      "req_len > FIDO_SERVICE_MAX_REQUEST",
                      "FIDO_CTAP2_ERR_REQUEST_TOO_LARGE",
                      "FIDO_U2F_SW_WRONG_LENGTH",
                      "FIDO_CTAPHID_HANDLER_DEFER",
                      "__atomic_compare_exchange_n(&core->busy",
                      "FIDO_CTAPHID_ERR_CHANNEL_BUSY",
                      "FIDO_SERVICE_RESETTING", "reset_pending_seq"):
            if token not in core_handler:
                errors.append(f"fido_service_core.c: handler missing {token}")
        for forbidden in ("wait_for_event", "prompt_request", "fido_store_", "fido_u2f_"):
            if forbidden in core_handler:
                errors.append("fido_service_core.c: handler must never block/call store/crypto "
                              f"(found {forbidden})")
    core_wait = _c_function_body(svc_core_c, "core_wait_for_user_presence")
    if core_wait is None:
        errors.append("fido_service_core.c: missing core_wait_for_user_presence")
    else:
        for token in ("core->plat.prompt_request", "core_deferred_cancelled",
                      "core->plat.prompt_cancel", "FIDO_U2F_UP_CANCELLED",
                      "FIDO_CTAPHID_STATUS_UP_NEEDED", "FIDO_SERVICE_CANCEL_WAIT_SLICES",
                      "FIDO_SERVICE_KEEPALIVE_INTERVAL_US", "core_epoch_current(core, epoch)"):
            if token not in core_wait:
                errors.append(f"fido_service_core.c: presence wait missing {token}")
        if "last_keepalive_us = now_us" not in core_wait or \
                "sent_keepalive = true" not in core_wait:
            errors.append("fido_service_core.c: keepalive timestamp must advance even if "
                          "queue rejects")
    prompt_trampoline = _c_function_body(svc_core_c, "core_prompt_done_trampoline")
    if prompt_trampoline is None or \
            "compare_exchange_n(&core->prompt_status" not in prompt_trampoline or \
            "active_prompt_token" not in prompt_trampoline:
        errors.append("fido_service_core.c: prompt callback must validate token and CAS "
                      "exactly one terminal result")
    core_dispatch = _c_function_body(svc_core_c, "core_worker_process_request")
    if core_dispatch is None:
        errors.append("fido_service_core.c: missing core_worker_process_request")
    else:
        for token in ("FIDO_CTAPHID_CMD_CBOR", "core_worker_process_ctap2_request",
                      "core_worker_process_u2f_request"):
            if token not in core_dispatch:
                errors.append(f"fido_service_core.c: request dispatcher missing {token}")
    core_process = _c_function_body(svc_core_c, "core_worker_process_u2f_request")
    if core_process is None:
        errors.append("fido_service_core.c: missing core_worker_process_u2f_request")
    else:
        for token in ("fido_u2f_start", "fido_u2f_confirm", "core_respond_session",
                      "core_wait_for_user_presence", "report_outcome",
                      "core_finish_worker_request", "prompt_status",
                      "report_outcome(core->plat.ctx, success)"):
            if token not in core_process:
                errors.append(f"fido_service_core.c: U2F worker process missing {token}")
        if core_process.count("report_outcome(") < 3:
            errors.append("fido_service_core.c: U2F outcome reporting must be tied to "
                          "confirmed prompt status (success boolean from response)")
        for forbidden in ("xSemaphore", "ulTaskNotifyTake", "fido_store_reset"):
            if forbidden in core_process:
                errors.append("fido_service_core.c: worker process must not block on RTOS")
    core_process_ct2 = _c_function_body(svc_core_c,
                                        "core_worker_process_ctap2_request")
    if core_process_ct2 is None:
        errors.append("fido_service_core.c: missing core_worker_process_ctap2_request")
    else:
        for token in ("fido_ctap2_start", "fido_ctap2_confirm",
                      "core_respond_ctap2_session", "core_wait_for_user_presence",
                      "core_worker_perform_reset", "report_outcome",
                      "core_finish_worker_request", "prompt_status",
                      "report_outcome(core->plat.ctx, success)"):
            if token not in core_process_ct2:
                errors.append(f"fido_service_core.c: CTAP2 worker process missing {token}")
        if core_process_ct2.count("report_outcome(") < 3:
            errors.append("fido_service_core.c: CTAP2 outcome reporting must be tied to "
                          "confirmed prompt status (success boolean from response)")
        for forbidden in ("xSemaphore", "ulTaskNotifyTake", "fido_store_reset"):
            if forbidden in core_process_ct2:
                errors.append("fido_service_core.c: worker process must not block on RTOS")
    clear_core = _c_function_body(svc_core_c, "core_finish_worker_request")
    if clear_core is None or "fido_u2f_session_zeroize" not in clear_core or \
            "fido_ctap2_session_zeroize" not in clear_core or \
            any(tok not in clear_core for tok in (
                "fido_zeroize(core->req", "fido_zeroize(core->resp",
                "fido_zeroize(&core->counter_ctx", "active_prompt_token",
                "core->req_cmd = 0u")):
        errors.append("fido_service_core.c: request cleanup must zeroize U2F/CTAP2 "
                      "sessions/req/resp/counter and clear prompt token")
    core_status = _c_function_body(svc_core_c, "fido_service_core_get_status")
    if core_status is None:
        errors.append("fido_service_core.c: missing get_status")
    else:
        for token in ("FIDO_SERVICE_UNINITIALIZED", "FIDO_SERVICE_READY",
                      "FIDO_SERVICE_STORAGE_ERROR", "snap_storage_ok"):
            if token not in core_status:
                errors.append(f"fido_service_core.c: status snapshot missing {token}")
    if "FIDO_SERVICE_READY" not in svc_core_h or \
            "FIDO_SERVICE_STORAGE_ERROR" not in svc_core_h or \
            "FIDO_SERVICE_RESETTING" not in svc_core_h:
        errors.append("fido_service_core.h: missing lifecycle states")
    # Glue delegates to the core; the core delegates protocol/crypto work to
    # the pure fido_ctap2 / fido_u2f engines. PIN/clientPIN, resident keys and
    # credential management remain out of scope everywhere.
    for label, code, tokens in (
        ("fido_service.c", svc_c,
         (r"\bfido_ctap2_", r"\bfido_cbor_", r"\bfido_ed25519_",
          r"\bclientpin\b", r"\bctap2_init\b")),
        ("fido_service_core.c", svc_core_c,
         (r"\bclientpin\b", r"\bctap2_init\b", r"\bfido_ed25519_",
          r"\bmbedtls_", r"\bfido_cbor_", r"\bfido_ctap2_cred",
          r"\bfido_ctap2_crypto", r"\bfido_ctap2_cbor")),
        ("fido_u2f.c", u2f_c,
         (r"FIDO_CTAPHID_CMD_CBOR", r"\bcbor_", r"\bed25519\b",
          r"\bclientpin\b", r"\bctap2_init\b")),
        ("fido_u2f.h", strip_c(u2f_h),
         (r"FIDO_CTAPHID_CMD_CBOR", r"\bcbor_", r"\bed25519\b",
          r"\bclientpin\b", r"\bctap2_init\b")),
    ):
        for token in tokens:
            if re.search(token, code, re.IGNORECASE):
                errors.append(f"{label}: out-of-scope PIN/resident/protocol logic ({token})")
    for log_line in re.findall(r"ESP_LOG[EWIDV]\([^;]*\);", svc_c_raw):
        low = log_line.lower()
        if any(bad in low for bad in ("master", "att_key", "att_cert",
                                      "s_worker_req", "s_worker_resp", "blob",
                                      "secret", "handle", "response")):
            errors.append("fido_service.c: ESP_LOG must not reference key/blob/request/response material")
    if "ESP_LOG_BUFFER_HEX" in svc_c:
        errors.append("fido_service.c: must not hex-dump buffers")
    attach_body = _c_function_body(svc_c, "fido_service_attach_usb")
    if attach_body is None or \
            "fido_usb_set_deferred_notify(service_deferred_notify" not in attach_body or \
            "fido_usb_set_handler(fido_service_ctaphid_handler" not in attach_body:
        errors.append("fido_service.c: attach must set deferred notify then handler")
    init_body = _c_function_body(svc_c, "fido_service_init")
    if init_body is None or "fido_ui_register_backend(&s_backend_ops)" not in init_body:
        errors.append("fido_service.c: init must register UI backend")
    if init_body is not None:
        for token in ("xSemaphoreCreateMutex", "xSemaphoreCreateBinary",
                      "fido_service_core_configure", "xTaskCreate",
                      "FIDO_SERVICE_WORKER_STACK_SIZE", "xSemaphoreTake(s_init_sem",
                      "FIDO_SERVICE_INIT_WAIT_MS", "FIDO_SERVICE_INIT_WAIT_SLICE_MS"):
            if token not in init_body:
                errors.append(f"fido_service.c: init missing {token}")
        if init_body.find("fido_ui_register_backend") < init_body.find("xTaskCreate"):
            errors.append("fido_service.c: worker should be created before backend registration")
        if init_body.find("xTaskCreate") > init_body.find("xSemaphoreTake(s_init_sem"):
            errors.append("fido_service.c: worker must be created before waiting on init")
        for forbidden in ("fido_store_", "fido_attest_", "mbedtls_", "fido_u2f_",
                          "nvs_open(", "nvs_get_blob(", "nvs_set_blob(",
                          "nvs_erase_all(", "nvs_commit("):
            if forbidden in init_body:
                errors.append("fido_service.c: main/init path must not run store/crypto/NVS "
                              f"work (found {forbidden})")

    # Deferred transport additions and existing invariants.
    if not re.search(r"#\s*define\s+FIDO_USB_DEFERRED_RESPONSE_MAX\s+2048u?\b", usb_h):
        errors.append("fido_usb.h: missing 2048-byte CTAP2 deferred response bound")
    for token in ("fido_usb_deferred_respond", "fido_usb_deferred_cancelled",
                  "fido_usb_set_deferred_notify"):
        if token not in usb_h or token not in usb_c:
            errors.append(f"fido_usb: missing deferred API {token}")
    if "FIDO_CTAPHID_HANDLER_DEFER" not in ctaphid_h or \
            "FIDO_CTAPHID_HANDLER_DEFER" not in svc_core_c:
        errors.append("fido_ctaphid/fido_service: missing HANDLER_DEFER contract")
    for token in ("fido_ctaphid_complete_dispatch_with",
                  "fido_ctaphid_dispatch_cancelled"):
        if token not in ctaphid_h or token not in ctaphid_c:
            errors.append(f"fido_ctaphid: missing deferred helper {token}")
    dispatch_with_body = _c_function_body(ctaphid_c, "fido_ctaphid_complete_dispatch_with")
    if dispatch_with_body is None or "dispatch_cancelled" not in dispatch_with_body:
        errors.append("fido_ctaphid.c: complete_dispatch_with must honor cancellation")
    cancelled_body = _c_function_body(ctaphid_c, "fido_ctaphid_dispatch_cancelled")
    if cancelled_body is None or "dispatch_claimed" not in cancelled_body or \
            "dispatch_cancelled" not in cancelled_body:
        errors.append("fido_ctaphid.c: dispatch_cancelled predicate missing")
    service_dispatch = _c_function_body(usb_c, "fido_usb_service_dispatch")
    if service_dispatch is None:
        errors.append("fido_usb.c: missing fido_usb_service_dispatch")
    else:
        for token in ("fido_ctaphid_dispatch_cancelled",
                      "fido_ctaphid_complete_dispatch_with",
                      "FIDO_CTAPHID_HANDLER_DEFER", "s_deferred_notify",
                      "s_deferred_active = true",
                      "fido_ctaphid_complete_dispatch("):
            if token not in service_dispatch:
                errors.append(f"fido_usb.c: dispatch missing {token}")
    reset_deferred = _c_function_body(usb_c, "fido_usb_service_reset")
    if reset_deferred is None:
        errors.append("fido_usb.c: missing fido_usb_service_reset")
    else:
        for token in ("had_deferred", "s_deferred_cancelled = true",
                      "fido_ctaphid_zeroize_dispatch_buffers",
                      "fido_ctaphid_release_dispatch"):
            if token not in reset_deferred:
                errors.append(f"fido_usb.c: reset missing {token}")
    respond_body = _c_function_body(usb_c, "fido_usb_deferred_respond")
    if respond_body is None:
        errors.append("fido_usb.c: missing fido_usb_deferred_respond")
    else:
        for token in ("FIDO_USB_DEFERRED_RESPONSE_MAX", "s_deferred_active",
                      "s_deferred_cancelled", "s_deferred_writing",
                      "s_deferred_cid == cid", "memcpy(s_deferred_resp_buf",
                      "s_deferred_resp_ready = true"):
            if token not in respond_body:
                errors.append(f"fido_usb.c: deferred_respond missing {token}")
    if "s_deferred_resp_buf" not in _c_function_body(usb_c, "fido_usb_init"):
        errors.append("fido_usb.c: init must clear deferred response buffer/state")
    for token in ("fido_ctaphid_complete_dispatch_with",
                  "fido_ctaphid_dispatch_cancelled"):
        if "--wrap=" + token not in makefile_raw:
            errors.append(f"tests/Makefile: test_fido_usb must wrap {token}")

    # UI prompt cancel contract + routing through GUI loop.
    for token in ("fido_ui_prompt_cancel", "Thread-safe", "non-blocking",
                  "FIDO_UI_PROMPT_CANCELLED"):
        if token not in display_h:
            errors.append(f"fido_ui.h: prompt cancel contract missing {token}")
    cancel_api = _c_function_body(gui_c, "fido_ui_prompt_cancel")
    if cancel_api is None:
        errors.append("keyboard_gui_fido.c: missing fido_ui_prompt_cancel")
    else:
        for token in ("fido_prompt_claim_load", "fido_prompt_claim_seq",
                      "fido_prompt_set_cancel_target(seq)", "drv_loop_post_event",
                      "FIDO_UI_EVENT_PROMPT_CANCEL", "sizeof(seq)"):
            if token not in cancel_api:
                errors.append(f"keyboard_gui_fido.c: prompt cancel missing {token}")
        if "lv_" in cancel_api:
            errors.append("keyboard_gui_fido.c: prompt cancel API must not touch LVGL")
        if "ESP_ERR_INVALID_STATE" not in cancel_api:
            errors.append("keyboard_gui_fido.c: prompt cancel must reject when idle")
    cancel_gui = _c_function_body(gui_c, "fido_prompt_cancel_in_gui")
    if cancel_gui is None:
        errors.append("keyboard_gui_fido.c: missing fido_prompt_cancel_in_gui")
    else:
        for token in ("fido_prompt_claim_seq(claim) != seq",
                      "FIDO_PROMPT_CLAIM_PREPARING",
                      "fido_prompt_set_cancel_target(seq)",
                      "fido_prompt_finish(FIDO_UI_PROMPT_CANCELLED)",
                      "fido_prompt_consume_cancel_target(seq)",
                      "fido_prompt_release_claim(seq)",
                      "req.callback(req.action, FIDO_UI_PROMPT_CANCELLED",
                      "fido_prompt_hide_feedback"):
            if token not in cancel_gui:
                errors.append(f"keyboard_gui_fido.c: cancel path missing {token}")
        prep_pos = cancel_gui.find("FIDO_PROMPT_CLAIM_PREPARING")
        consume_pos = cancel_gui.find("fido_prompt_consume_cancel_target(seq)")
        if prep_pos < 0 or consume_pos < 0 or prep_pos > consume_pos:
            errors.append("keyboard_gui_fido.c: PREPARING cancel must only tag target, "
                          "not consume/release unpublished payload")
    cancel_event = _c_function_body(gui_c, "fido_prompt_cancel_event_handler")
    if cancel_event is None:
        errors.append("keyboard_gui_fido.c: missing cancel event handler")
    else:
        for token in ("memcpy(&seq, event_data, sizeof(seq))",
                      "fido_prompt_claim_seq(claim) != seq",
                      "FIDO_PROMPT_CLAIM_IDLE",
                      "fido_prompt_set_cancel_target(seq)",
                      "fido_prompt_cancel_in_gui(seq)"):
            if token not in cancel_event:
                errors.append(f"keyboard_gui_fido.c: cancel event handler missing {token}")
    request_event = _c_function_body(gui_c, "fido_prompt_request_event_handler")
    if request_event is None:
        errors.append("keyboard_gui_fido.c: missing request event handler")
    else:
        for token in ("memcpy(&seq, event_data, sizeof(seq))",
                      "fido_prompt_show_pending(seq)"):
            if token not in request_event:
                errors.append(f"keyboard_gui_fido.c: request event handler missing {token}")
    poll_body = _c_function_body(gui_c, "fido_ui_poll")
    if poll_body is None or "s_cancel_target_seq" not in poll_body or \
            "fido_prompt_cancel_in_gui" not in poll_body or \
            "fido_prompt_claim_seq(claim) == cancel_target" not in poll_body:
        errors.append("keyboard_gui_fido.c: poll must apply only a cancel targeting "
                      "the current claim generation")
    init_gui = _c_function_body(gui_c, "keyboard_gui_fido_init")
    if init_gui is None or "FIDO_UI_EVENT_PROMPT_CANCEL" not in init_gui or \
            "FIDO_UI_EVENT_PROMPT_REQUEST" not in init_gui:
        errors.append("keyboard_gui_fido.c: init must register request and cancel event handlers")
    request_body = _c_function_body(gui_c, "fido_ui_prompt_request")
    if request_body is None or "fido_prompt_try_reserve" not in request_body:
        errors.append("keyboard_gui_fido.c: new prompt request must reserve a fresh generation")
    reset_action = _c_function_body(gui_c, "fido_reset_action")
    if reset_action is None:
        errors.append("keyboard_gui_fido.c: missing reset action")
    else:
        p_running = reset_action.find("FIDO_RESET_RUNNING")
        p_render = reset_action.find("fido_screen_render(gui)", p_running)
        p_call = reset_action.find("fido_ui_reset_credentials()")
        p_done = reset_action.find("FIDO_RESET_DONE_OK")
        p_fail = reset_action.find("FIDO_RESET_DONE_FAIL")
        if min(p_running, p_render, p_call, p_done, p_fail) < 0 or \
                not (p_running < p_render < p_call < p_done) or \
                "Resetting..." not in gui_path.read_text(encoding="utf-8"):
            errors.append("keyboard_gui_fido.c: reset must show Resetting.../RUNNING, "
                          "then call GUI-safe backend reset and render OK/FAIL")
    gui_raw = gui_path.read_text(encoding="utf-8")
    if "Initializing..." not in gui_raw or "Storage error" not in gui_raw:
        errors.append("keyboard_gui_fido.c: status screen must distinguish Initializing... "
                      "from Storage error")

    # Boot wiring: service init after NVS and before any GUI path; USB attach
    # between engine init and HID enable; tick in main loop.
    app_main = _c_function_body(main_c, "app_main")
    if app_main is None:
        errors.append("mk32_main.c: missing app_main")
    else:
        seq = ("nvs_flash_init(", "fido_service_init()", "fido_usb_init()",
               "fido_service_attach_usb()", "enable_usb_hid()")
        pos = [app_main.find(tok) for tok in seq]
        if any(p < 0 for p in pos) or pos != sorted(pos):
            errors.append(
                "mk32_main.c: boot order must be nvs, fido_service_init, "
                "fido_usb_init, attach_usb, enable_usb_hid"
            )
        service_pos = app_main.find("fido_service_init()")
        gui_positions = [app_main.find("init_led_and_gui()"),
                         app_main.find("try_complete_usb_boot()")]
        gui_positions = [p for p in gui_positions if p >= 0]
        if not gui_positions or any(p < service_pos for p in gui_positions):
            errors.append("mk32_main.c: fido_service_init must precede both boot GUI paths")
        if app_main.count("fido_service_init()") != 1 or \
                app_main.count("fido_service_attach_usb()") != 1 or \
                app_main.count("fido_usb_init()") != 1:
            errors.append("mk32_main.c: FIDO init/attach must each be called once")
        if "fido_usb_tick(" not in app_main:
            errors.append("mk32_main.c: main loop missing fido_usb_tick")
        for forbidden in ("fido_store_", "fido_attest_", "mbedtls_",
                          "fido_service_core_worker_", "nvs_open"):
            if forbidden in app_main:
                errors.append("mk32_main.c: main/app_main must not run store/crypto/"
                              f"attestation/NVS init work (found {forbidden})")

    # Host test wiring and coverage markers.
    for test_name in ("test_fido_keyhandle", "test_fido_attest",
                      "test_fido_store", "test_fido_u2f", "test_fido_service",
                      "test_fido_ctap2_cbor", "test_fido_ed25519",
                      "test_fido_ctap2"):
        if not re.search(r"^" + test_name + r"\s*:", makefile_raw, re.MULTILINE):
            errors.append(f"tests/Makefile: missing {test_name} build target")
        if "./" + test_name not in makefile_raw:
            errors.append(f"tests/Makefile: {test_name} must run under make test")
    if "test_fido_crypto_unavailable" not in makefile_raw or \
            not re.search(r"^test_fido_crypto_unavailable\s*:", makefile_raw, re.MULTILINE):
        errors.append("tests/Makefile: missing loud failure target when mbedTLS unavailable")
    if "-DFIDO_UI_TEST_HOOKS" not in makefile_raw:
        errors.append("tests/Makefile: test_fido_ui must enable guarded UI reservation test hook")
    if "#ifdef FIDO_UI_TEST_HOOKS" not in gui_c:
        errors.append("keyboard_gui_fido.c: reservation test hook must be #ifdef guarded")
    for src in ("bignum.c", "ecp.c", "ecdsa.c", "hmac_drbg.c", "asn1parse.c",
                "asn1write.c", "oid.c", "pk.c", "pk_ecc.c", "pkparse.c",
                "pkwrite.c", "pk_wrap.c", "x509.c", "x509_create.c",
                "x509_crt.c", "x509write.c", "x509write_crt.c"):
        if src not in makefile_raw:
            errors.append(f"tests/Makefile: MBEDTLS_HOST_SRCS missing {src}")
    for macro in ("MBEDTLS_X509_CRT_WRITE_C", "MBEDTLS_X509_CREATE_C",
                  "MBEDTLS_ASN1_WRITE_C", "MBEDTLS_PK_WRITE_C",
                  "MBEDTLS_ECDSA_C", "MBEDTLS_ECDSA_DETERMINISTIC",
                  "MBEDTLS_ECP_DP_SECP256R1_ENABLED",
                  "MBEDTLS_CIPHER_MODE_CBC"):
        if macro not in mbedtls_cfg:
            errors.append(f"tests/mbedtls_host_config.h: missing {macro}")

    test_expectations = {
        "test_fido_keyhandle.c": ("EXPECTED_HANDLE", "fido_keyhandle_wrap",
                                  "fido_keyhandle_unwrap", "fido_ec_validate_scalar"),
        "test_fido_attest.c": ("fido_attest_create_identity", "fido_attest_validate",
                               "mbedtls_x509_crt_parse_der", "mbedtls_pk_verify"),
        "test_fido_store.c": ("first_init", "0xFFFFFE00", "0xFFFFFF00",
                              "FIDO_ERR_EXHAUSTED", "fido_store_reset",
                              "fake_erase_all", "write_ctr_bound",
                              "build_meta_blob", "test_crc32"),
        "test_fido_u2f.c": ("FIDO_U2F_P1_DONT_ENFORCE_UP", "7609",
                            "fido_u2f_openssh_app_hash", "FIDO_ERR_EXHAUSTED",
                            "FIDO_U2F_SW_CONDITIONS_NOT_SATISFIED", "fido_u2f_confirm"),
        "test_fido_usb.c": ("FIDO_CTAPHID_HANDLER_DEFER", "__wrap_fido_ctaphid_complete_dispatch_with",
                            "fido_usb_deferred_respond", "fido_usb_deferred_cancelled",
                            "FIDO_CTAPHID_ERR_CHANNEL_BUSY", "FIDO_CTAPHID_CMD_CANCEL",
                            "FIDO_CTAPHID_CMD_INIT", "fido_usb_reset()",
                            "fido_usb_send_keepalive"),
        "test_fido_ui.c": ("fido_ui_prompt_cancel", "FIDO_UI_PROMPT_CANCELLED",
                           "s_drv_post_fail", "fido_ui_poll", "menu_state_accept_keys",
                           "test_prompt_cancel_generations_and_reservation",
                           "fido_ui_test_prompt_reserved_hook",
                           "s_reserved_hook_cancel_rc",
                           "test_ctap2_prompt_actions_and_disabled_reset",
                           "FIDO_UI_ACTION_CTAP2_REGISTER",
                           "FIDO_UI_ACTION_CTAP2_LOGIN",
                           "FIDO_UI_ACTION_CTAP2_RESET"),
        "test_fido_service.c": ("fido_service_core_worker_store_init",
                                "fido_service_core_handle_ctaphid",
                                "fido_service_core_get_status",
                                "fido_service_core_request_reset",
                                "fido_service_core_request_enable",
                                "fido_service_core_reset_completed",
                                "fido_service_core_enable_completed",
                                "FIDO_SERVICE_STORAGE_ERROR",
                                "FIDO_SERVICE_RESETTING",
                                "FIDO_CTAPHID_ERR_CHANNEL_BUSY",
                                "FIDO_SERVICE_CANCEL_WAIT_SLICES",
                                "SCRIPT_TRANSPORT_CANCEL",
                                "SCRIPT_RESET", "report_calls",
                                "FIDO_U2F_SW_CONDITIONS_NOT_SATISFIED",
                                "getinfo_req",
                                "FIDO_SERVICE_ACTION_CTAP2_REGISTER",
                                "FIDO_SERVICE_ACTION_CTAP2_LOGIN",
                                "FIDO_SERVICE_ACTION_CTAP2_RESET",
                                "FIDO_CTAP2_ERR_NO_CREDENTIALS"),
        "test_fido_ctap2_cbor.c": ("FIDO_CBOR_ERR_NONCANONICAL",
                                   "FIDO_CBOR_ERR_DUPLICATE_KEY",
                                   "FIDO_CBOR_ERR_UTF8",
                                   "FIDO_CBOR_ERR_LIMIT",
                                   "FIDO_CBOR_MAX_BYTES", "7609", "7610",
                                   "FIDO_CBOR_MAX_DEPTH",
                                   "tag_only", "tag_map_key", "tag_map_value",
                                   "tag_array_elem", "key64", "key65",
                                   "fido_cbor_validate", "fido_cbor_write_map"),
        "test_fido_ed25519.c": ("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
                                "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a",
                                "4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb",
                                "c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7",
                                "test_strict_verification", "NONCANON_ID",
                                "SIGNBIT_ID", "ORDER8",
                                "fido_ed25519_sign", "fido_ed25519_verify"),
        "test_fido_ctap2.c": ("GETINFO_RESP", "GETKEYAGREEMENT_RESP",
                              "CLIENTPIN_SUBCMD_GET_KEY_AGREEMENT",
                              "INVALID_SUBCOMMAND", "ED_HANDLE_HMAC",
                              "ES_HANDLE_HMAC", "CRED_HANDLE_RANDOM",
                              "HMAC_AUTHDATA32", "HMAC_AUTHDATA64",
                              "HMAC_CIPHERTEXT32", "CREDENTIAL_EXCLUDED",
                              "USER_ACTION_TIMEOUT", "NO_CREDENTIALS",
                              "check_getinfo_contract",
                              "futureOption",
                              "excluded_ups",
                              "fido_ctap2_start", "fido_ctap2_confirm",
                              "fido_ctap2_cred_unwrap",
                              "fido_ctap2_aes256_cbc_decrypt"),
    }
    for filename, tokens in test_expectations.items():
        path = root / "tests" / filename
        if not path.is_file():
            errors.append(f"tests/{filename}: missing U2F host test file")
            continue
        content = path.read_text(encoding="utf-8")
        for token in tokens:
            if token not in content:
                errors.append(f"tests/{filename}: missing test coverage marker {token}")
        if filename == "test_fido_ctap2.c":
            for forbidden in ("FIDO_CTAP2_MIN_PIN_LENGTH", "minPINLength"):
                if forbidden in content:
                    errors.append(f"tests/{filename}: forbidden getInfo key 13 marker {forbidden!r}")

    # Documentation: feature, security prototype warning, OpenSSH steps,
    # limitations and honest no-hardware validation disclosure.
    for name in ("README.md", "README_CN.md"):
        doc_path = root / name
        if not doc_path.is_file():
            errors.append(f"FIDO U2F: missing {name}")
            continue
        doc = doc_path.read_text(encoding="utf-8")
        low = doc.lower()
        for token in ("u2f", "ctap1", "ssh-keygen -t ecdsa-sk",
                      "sk-ecdsa-sha2-nistp256@openssh.com",
                      "fido", "att_key", "att_cert", "ctr", "meta",
                      "0xfffffeff", "0xffffff00", "p1=0x08",
                      "0x6985", "0x6a80", "0x6b00", "0x6f00",
                      "secure boot", "flash encryption", "nvs encryption",
                      "efuse", "ssh -vvv", "not run",
                      "make -c tests clean test",
                      "python3 tests/check_static.py .",
                      "ctap2", "ed25519", "ble fido"):
            if token not in low:
                errors.append(f"{name}: missing Phase 1 U2F documentation token {token!r}")
        if "prototype" not in low and "原型" not in doc:
            errors.append(f"{name}: must warn that the Phase 1 security model is a prototype")
        if "no hardware" not in low and "无真机" not in doc and "未进行" not in doc:
            errors.append(f"{name}: must disclose that hardware/OS E2E validation was not run")
        if "0xfffffe00" not in low or "0xffffff00" not in low:
            errors.append(f"{name}: must document counter last window/max bound")
        if "nvs_erase_all" not in low:
            errors.append(f"{name}: must document reset scope (nvs_erase_all on fido namespace)")
        for token in ("12 kib", "deferred-cancelled", "check-only",
                      "fido_ui_prompt_report_outcome"):
            if token not in low:
                errors.append(f"{name}: missing worker/cancel/outcome documentation token {token!r}")
        for token in ("hmac-secret", "eddsa", "getinfo",
                      "makecredential", "getassertion", "authenticatorreset",
                      "clientpin", "getkeyagreement", "invalid_subcommand",
                      "pinuvauthprotocols", "key 13",
                      "invalid_option", "unsupported_option",
                      "credential_excluded",
                      "saltauth", "sha-256", "hmac-sha256",
                      "credrandomwithuv", "credrandomwithoutuv",
                      "aes-256-cbc", "zero iv", "resident", "none", "161",
                      "iram", "16,383", "16,384", "5.4.4", "5.4.3",
                      "fido-c2-v1", "openSSH_9.2p1 Debian-2+deb12u10, OpenSSL 3.0.22 25 Aug 2026".lower(),
                      "ssh-keygen -t ed25519-sk", "ssh-add",
                      "non-resident", "not run", "0x3e"):
            if token not in low:
                errors.append(f"{name}: missing CTAP2 documentation token {token!r}")
        for forbidden in ("clientpin:false", "minpinlength", "min_pin_length",
                          "pinuvautprotocols` is omitted",
                          "pinuvautprotocols` is not advertised",
                          "不广播 `pinuvautprotocols`"):
            if forbidden in low:
                errors.append(f"{name}: forbidden stale getInfo documentation text {forbidden!r}")


def check_fido_ctap2_invariants(root, errors):
    base = root / "components" / "fido_ctap2"
    names = ("fido_ctap2.c", "fido_ctap2_cbor.c", "fido_ctap2_crypto.c",
             "fido_ctap2_cred.c", "fido_ed25519.c")
    headers = ("fido_ctap2.h", "fido_ctap2_cbor.h", "fido_ctap2_crypto.h",
               "fido_ctap2_cred.h", "fido_ed25519.h")
    raw = {}
    for name in names:
        path = base / name
        if not path.is_file():
            errors.append(f"fido_ctap2: missing {name}")
        else:
            raw[name] = path.read_text(encoding="utf-8")
    for name in headers:
        path = base / "include" / name
        if not path.is_file():
            errors.append(f"fido_ctap2: missing include/{name}")
        else:
            raw[name] = path.read_text(encoding="utf-8")
    if len(raw) != len(names) + len(headers):
        return
    # Pure host-testable component: no ESP-IDF/RTOS/NVS/UI/USB includes.
    for name in names:
        for inc in re.findall(r"#\s*include\s*[<\"]([^>\"]+)[>\"]",
                              raw[name]):
            low = inc.lower()
            if any(tok in low for tok in ("esp_", "freertos", "nvs", "lvgl",
                                          "tinyusb", "fido_usb", "fido_ui",
                                          "fido_service")):
                errors.append(f"fido_ctap2/{name}: non-pure include {inc!r}")
    cbor_h = raw["fido_ctap2_cbor.h"]
    for pattern in (r"#define FIDO_CBOR_MAX_BYTES 7609u",
                    r"#define FIDO_CBOR_MAX_DEPTH 4u",
                    r"#define FIDO_CBOR_MAX_ITEMS 256u",
                    r"#define FIDO_CBOR_MAX_KEY_BYTES 64u"):
        if not re.search(pattern.replace(" ", r"\s+"), cbor_h):
            errors.append(f"fido_ctap2_cbor.h: missing limit {pattern}")
    ct2_h = raw["fido_ctap2.h"]
    for pattern in (r"#define FIDO_CTAP2_MAX_REQUEST FIDO_CBOR_MAX_BYTES",
                    r"#define FIDO_CTAP2_MAX_RESPONSE 2048u",
                    r"#define FIDO_CTAP2_MAX_CREDENTIAL_COUNT 8u",
                    r"#define FIDO_CTAP2_MAX_CREDENTIAL_ID_LENGTH FIDO_CTAP2_CRED_ID_SIZE",
                    r"#define FIDO_CTAP2_CLIENTPIN_SUBCMD_GET_KEY_AGREEMENT 0x02u",
                    r"#define FIDO_CTAP2_ERR_INVALID_SUBCOMMAND 0x3Eu",
                    r"#define FIDO_CTAP2_ERR_CREDENTIAL_EXCLUDED 0x19u",
                    r"#define FIDO_CTAP2_ERR_PIN_REQUIRED 0x36u"):
        if not re.search(pattern.replace(" ", r"\s+"), ct2_h):
            errors.append(f"fido_ctap2.h: missing constant {pattern}")
    ct2_raw = raw["fido_ctap2.c"]
    for forbidden in ("FIDO_CTAP2_MIN_PIN_LENGTH", "minPINLength"):
        if forbidden in ct2_h or forbidden in ct2_raw:
            errors.append(f"fido_ctap2: forbidden getInfo key 13 marker {forbidden!r}")
    ct2_c = strip_c(ct2_raw)
    if "fido_cbor_validate(" not in ct2_c:
        errors.append("fido_ctap2.c: request CBOR must be validated before parsing")
    for forbidden in ("FIDO_CTAP2_CMD_CREDENTIAL_MGMT",
                      "FIDO_CTAP2_CMD_BIO_ENROLLMENT", "FIDO_CTAP2_CMD_LARGE_BLOBS",
                      "FIDO_CTAP2_CMD_CONFIG", "FIDO_CTAP2_CMD_SELECTION"):
        if forbidden in ct2_c:
            errors.append(f"fido_ctap2.c: out-of-scope command implemented ({forbidden})")
    for token in ("FIDO_CTAP2_CMD_CLIENT_PIN",
                  "FIDO_CTAP2_CLIENTPIN_SUBCMD_GET_KEY_AGREEMENT",
                  "FIDO_CTAP2_ERR_INVALID_SUBCOMMAND",
                  "handle_client_pin_start", "build_key_agreement_response"):
        if token not in ct2_c:
            errors.append(f"fido_ctap2.c: missing minimal clientPIN getKeyAgreement support ({token})")
    for name, src in raw.items():
        low = src.lower()
        for forbidden in ("hkdf", "ctap hmac-secret", "hmac_secret_kdf",
                          "fido_ctap2_hmac_secret_kdf"):
            if forbidden in low:
                errors.append(f"fido_ctap2/{name}: forbidden legacy hmac-secret KDF token {forbidden!r}")
    for forbidden in ("fido_store_", "nvs_", "esp_", "ESP_LOG",
                      "fido_u2f_start", "fido_u2f_confirm"):
        if forbidden in ct2_c:
            errors.append(f"fido_ctap2.c: forbidden NVS/log/U2F dependency ({forbidden})")
    getinfo = _c_function_body(ct2_raw, "build_getinfo")
    if getinfo is None:
        errors.append("fido_ctap2.c: missing build_getinfo")
    else:
        if not re.search(r"fido_cbor_write_map\(&w,\s*10u\)", getinfo):
            errors.append("fido_ctap2.c: getInfo map must contain 10 entries")
        for key in ("rk", "uv", "plat"):
            pat = (r'fido_cbor_write_text\(&w,\s*"' + key +
                   r'",\s*\d+u?\);\s*\}\s*if \(rc == FIDO_CBOR_OK\) \{\s*'
                   r'rc = fido_cbor_write_bool\(&w,\s*false\)')
            if not re.search(pat, getinfo):
                errors.append(f"fido_ctap2.c: getInfo option {key} must be false")
        if not re.search(r'fido_cbor_write_text\(&w,\s*"up",\s*2u\);\s*\}\s*'
                         r'if \(rc == FIDO_CBOR_OK\) \{\s*'
                         r'rc = fido_cbor_write_bool\(&w,\s*true\)', getinfo):
            errors.append("fido_ctap2.c: getInfo option up must be true")
        if '"clientPin"' in getinfo:
            errors.append("fido_ctap2.c: getInfo must not advertise clientPin")
        if not re.search(
                r'fido_cbor_write_uint\(&w,\s*6u\);\s*\}\s*'
                r'if \(rc == FIDO_CBOR_OK\) \{\s*'
                r'rc = fido_cbor_write_array\(&w,\s*1u\);\s*\}\s*'
                r'if \(rc == FIDO_CBOR_OK\) \{\s*'
                r'rc = fido_cbor_write_uint\(&w,\s*1u\);\s*\}\s*'
                r'if \(rc == FIDO_CBOR_OK\) \{\s*'
                r'rc = fido_cbor_end_array\(&w\)', getinfo):
            errors.append("fido_ctap2.c: getInfo must advertise pinUvAuthProtocols [1]")
        if re.search(r"fido_cbor_write_uint\(&w,\s*13u\)", getinfo):
            errors.append("fido_ctap2.c: getInfo must not include key 13 (minPINLength)")
        for token in ('"FIDO_2_0"', '"hmac-secret"', '"usb"',
                      "FIDO_CTAP2_MAX_REQUEST",
                      "FIDO_CTAP2_MAX_CREDENTIAL_COUNT",
                      "FIDO_CTAP2_MAX_CREDENTIAL_ID_LENGTH",
                      '"public-key"'):
            if token not in getinfo:
                errors.append(f"fido_ctap2.c: getInfo missing {token}")
        if "credMgmt" in getinfo:
            errors.append("fido_ctap2.c: getInfo must not claim credMgmt")
    opts_body = _c_function_body(ct2_raw, "parse_options")
    opts_c = strip_c(opts_body) if opts_body is not None else ""
    if opts_body is None:
        errors.append("fido_ctap2.c: missing parse_options")
    else:
        for token in ("!known", "fido_cbor_skip_item(r, 1u)",
                      "!make_credential || value",
                      "FIDO_CTAP2_ERR_UNSUPPORTED_OPTION",
                      "FIDO_CTAP2_ERR_INVALID_OPTION"):
            if token not in opts_c:
                errors.append(f"fido_ctap2.c: parse_options missing {token}")
        if not re.search(
                r"return\s+make_credential\s*\?\s*"
                r"FIDO_CTAP2_ERR_INVALID_OPTION\s*:\s*"
                r"FIDO_CTAP2_ERR_UNSUPPORTED_OPTION\s*;",
                opts_c):
            errors.append("fido_ctap2.c: parse_options must map up=false to INVALID_OPTION for MakeCredential and UNSUPPORTED_OPTION for GetAssertion")
    for token in ("parse_options(r, true)", "parse_options(r, false)"):
        if token not in ct2_c:
            errors.append(f"fido_ctap2.c: missing per-command option parse {token}")
    hmac_body = _c_function_body(ct2_raw, "parse_hmac_secret_ext")
    if hmac_body is None:
        errors.append("fido_ctap2.c: missing parse_hmac_secret_ext")
    else:
        hmac_c = strip_c(hmac_body)
        auth_idx = hmac_c.find("salt_auth_len != 16u")
        enc_idx = hmac_c.find("salt_enc_len != 32u")
        if auth_idx < 0 or enc_idx < 0 or auth_idx > enc_idx:
            errors.append("fido_ctap2.c: hmac-secret must verify saltAuth before saltEnc length/decrypt")
    for token in ('"none"', '"fmt"', '"attStmt"', '"authData"',
                  '"signature"', '"credential"', '"public-key"'):
        if token not in ct2_raw:
            errors.append(f"fido_ctap2.c: missing attestation/assertion field {token}")
    cred_c = strip_c(raw["fido_ctap2_cred.c"])
    cred_h = raw["fido_ctap2_cred.h"]
    for token in ('"fido-c2-v1"', "FIDO_CTAP2_CRED_ID_SIZE", "FIDO_CTAP2_CRED_FLAG_EDDSA",
                  "FIDO_CTAP2_CRED_FLAG_HMAC_SECRET", "fido_zeroize"):
        if token not in cred_c and token not in cred_h:
            errors.append(f"fido_ctap2_cred: missing {token}")
    if "FIDO_CTAP2_CRED_ID_SIZE 161u" not in cred_h:
        errors.append("fido_ctap2_cred.h: credential handle size must be 161")
    if "CTAP2_CRED_PLAINTEXT_SIZE 129u" not in cred_c:
        errors.append("fido_ctap2_cred.c: wrapped handle plaintext size must be 129")
    if "FIDO_NVS_KEY_" in cred_c or "FIDO_NVS_KEY_" in ct2_c:
        errors.append("fido_ctap2: must not add NVS records")
    ed_c = strip_c(raw["fido_ed25519.c"])
    for token in ("sha512", "pt_scalarmult", "pt_scalarbase", "secure_zero",
                  "point_encoding_canonical", "pt_is_small_order"):
        if token not in ed_c:
            errors.append(f"fido_ed25519.c: missing {token}")
    cbor_c = strip_c(raw["fido_ctap2_cbor.c"])
    for token in ("mt == 6u", "key_len > FIDO_CBOR_MAX_KEY_BYTES"):
        if token not in cbor_c:
            errors.append(f"fido_ctap2_cbor.c: missing strict validation {token}")
    crypto_h = raw["fido_ctap2_crypto.h"]
    for token in ("FIDO_CTAP2_KEY_AGREEMENT_PRIV_SIZE 32u",
                  "FIDO_CTAP2_KEY_AGREEMENT_PUB_SIZE 65u",
                  "fido_ctap2_key_agreement_ensure",
                  "fido_ctap2_ecdh_p256",
                  "fido_ctap2_key_agreement_zeroize",
                  "fido_ctap2_aes256_cbc_encrypt",
                  "fido_ctap2_aes256_cbc_decrypt",
                  "fido_ctap2_ct_equal"):
        if token not in crypto_h:
            errors.append(f"fido_ctap2_crypto.h: missing {token}")
    # Documentation: CTAP2 support matrix, hmac-secret protocol v1 and
    # limitations.
    for name in ("README.md", "README_CN.md"):
        path = root / name
        if not path.is_file():
            errors.append(f"fido_ctap2: missing {name}")
            continue
        doc = path.read_text(encoding="utf-8")
        low = doc.lower()
        for token in ("hmac-secret", "eddsa", "getinfo", "makecredential",
                      "getassertion", "authenticatorreset", "clientpin",
                      "getkeyagreement", "invalid_subcommand",
                      "pinuvauthprotocols", "key 13",
                      "invalid_option", "unsupported_option",
                      "credential_excluded", "saltauth",
                      "sha-256", "hmac-sha256", "credrandomwithuv",
                      "credrandomwithoutuv", "aes-256-cbc", "zero iv",
                      "resident", "none", "161", "fido-c2-v1",
                      "iram", "16,383", "16,384", "5.4.4", "5.4.3",
                      "openssh_9.2p1 debian-2+deb12u10, openssl 3.0.22 25 aug 2026",
                      "ssh-keygen -t ed25519-sk", "ssh-add", "ssh -i",
                      "non-resident", "not run", "0x7f", "invalid_parameter",
                      "pin_auth_invalid", "invalid_subcommand", "0x3e"):
            if token not in low:
                errors.append(f"{name}: missing Phase 2 CTAP2 documentation token {token!r}")
        for forbidden in ("hkdf", "ctap hmac-secret", "spec deviation", "规范偏差",
                          "clientpin:false", "minpinlength", "min_pin_length",
                          "pinuvautprotocols` is omitted",
                          "pinuvautprotocols` is not advertised",
                          "不广播 `pinuvautprotocols`"):
            if forbidden in low:
                errors.append(f"{name}: forbidden legacy/stale CTAP2 documentation text {forbidden!r}")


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
    check_mouse_invariants(root, errors)
    check_password_backup_invariants(root, errors)
    check_password_restore_invariants(root, errors)
    check_password_lockout_policy_invariants(root, errors)
    check_ble_power_and_fsm_invariants(root, errors)
    check_menu_timeout_invariants(root, errors)
    check_menu_enter_feedback_invariants(root, errors)
    check_password_menu_cleanup_invariants(root, errors)
    check_password_icon_invariants(root, errors)
    check_fido_ui_invariants(root, errors)
    check_fido_ctaphid_invariants(root, errors)
    check_fido_u2f_invariants(root, errors)
    check_fido_ctap2_invariants(root, errors)
    check_board_flash_and_partition_invariants(root, errors)
    check_ble_connection_limit_config(root, errors)
    check_ble_device_connection_capacity(root, errors)

    if errors:
        for error in errors:
            print(f"Static check failed: {error}", file=sys.stderr)
        return 1

    print(
        "Static checks passed: no update_report_target references; "
        "GAP/GATTS callback registration and advertising start call sites are unique; "
        "USB boot gating and deferred-init wiring invariants hold; "
        "mouse report ID/descriptor and mouse-path routing invariants hold; "
        "encrypted vault backup/admin/restore GATT, name-key, revision and read-only invariants hold; "
        "restore protocol constants, double-buffer/control wiring, no new GATT chars and no legacy rNN/v2 compatibility hold; "
        "fixed 60 s local-password lockout cap and non-escalating docs/GUI invariants hold; "
        "BLE battery-idle deinit, pure-C FSM/sequencer, monotonic tokens, teardown sleep-safety and Report Target isolation invariants hold; "
        "menu timeout event/navigation/render refresh, update-rate transitions, typing pause, password timing, "
        "graphical widget (LVGL 9 textarea/checkbox/button/flag, checkbox indicator padding) "
        "and Password-visit entry/exit lock-branch invariants hold; "
        "password menu unified neutral-palette tile icon wiring, RGB565A8 format, shared midnight-navy tile/rounded-tile alpha footprint, warm-white/gold palette discipline, key+plus Add glyph, embedded SVG provenance, recolor consumer coverage and distinct glyph masks hold; "
        "monochrome display icons use A8 masks and colored icons keep their formats; "
        "8MB flash defaults and 8MB dual-OTA partition layout (0x3f0000 slots, aligned, non-overlapping) hold; "
        "BLE 6-connection ACL/MAX_ACT=8/EFF=8/SMP_MAX_BONDS=15 config and legacy BTDM max-connection removal hold; "
        "ble_device connection wrappers scale from CONFIG_BT_ACL_CONNECTIONS without hard-coded 4-connection limits; "
        "Security Key menu/capability gating, prompt/reset suppression, 30s/10s timeouts and input-capture invariants hold; "
        "FIDO HID interface/descriptor/EP routing, CTAPHID pure-engine boundaries, deferred task-context dispatch, single-owner main-loop engine processing outside short critical sections, 32-report OUT ring, TX retry/head token, bounded queue/timeout wiring and host tests hold; "
        "FIDO U2F/CTAP1 pure-engine purity, fixed key-handle/attestation/store/counter layout, first-init ordering/fail-closed storage, X.509 validity/compile guards, deferred worker/cancel/epoch wiring, prompt-cancel UI routing, fail-loud mbedTLS host tests and prototype/OpenSSH documentation invariants hold"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
