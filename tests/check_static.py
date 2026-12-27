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


def _c_function_body(code, name):
    match = re.search(r"\b" + re.escape(name) + r"\s*\([^;{]*\)\s*\{", code)
    if not match:
        return None
    open_brace = match.end() - 1
    close_brace = _match_delimiter(code, open_brace, "{", "}")
    if close_brace < 0:
        return None
    return code[open_brace + 1 : close_brace]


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
            ["ble_hid_begin_deinit", "keyboard_mouse_release_locked", "esp_hidd_dev_deinit"],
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

    if errors:
        for error in errors:
            print(f"Static check failed: {error}", file=sys.stderr)
        return 1

    print(
        "Static checks passed: no update_report_target references; "
        "GAP/GATTS callback registration and advertising start call sites are unique; "
        "USB boot gating and deferred-init wiring invariants hold; "
        "mouse report ID/descriptor and mouse-path routing invariants hold; "
        "encrypted vault backup/admin GATT, name-key and read-only invariants hold"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
