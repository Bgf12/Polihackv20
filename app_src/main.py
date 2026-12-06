import asyncio
import math
import re
import time

import flet as ft
import requests

GATEWAY = "http://192.168.0.102"   # your gateway's IP

# ---------- colors (hex codes) ----------
BG = "#0f141b"        # page background
PANEL = "#151b24"     # side panel and top bar
CARD = "#1f2733"      # cards and buttons
TEXT = "#e8edf3"      # main text
MUTED = "#8a98a8"     # small, quiet text
ACCENT = "#3b82f6"    # the selected floor
OFF = "#2f3a48"       # a switched-off dot
GREEN = "#22c55e"
RED = "#ef4444"
ORANGE = "#f59e0b"
GREY = "#6b7785"

STATE_COLORS = {
    "SAFE": GREEN,
    "BLOCKED": RED,
    "UNKNOWN": GREY,
}

DEFAULT_VIEWBOX = [0.0, 0.0, 800.0, 600.0]

# ---------- sizes (in logical pixels; they stay the same when the window is resized) ----------
PANEL_WIDTH = 140      # floor list on the left
STRIP_HEIGHT = 46      # floor list along the top (narrow screens)
STATUS_HEIGHT = 52     # top bar
PLAN_PADDING = 12      # empty space around the plan
DETAILS_WIDTH = 280    # room details panel
PRIORITY_WIDTH = 270   # priority list on the right
EXTRA_MARGIN = 0       # raise this (for example 20) if the plan is cut off at the edges
COMPACT_BELOW = 900    # screens narrower than this (in px) use the compact layout

# ---------- the camera in the details panel ----------
# One picture is taken each time a room's details are opened, and no more after that.
CAMERA_TIMEOUT = 15    # seconds to wait for the camera's picture

# ---------- the emergency priority list ----------
# The same calculation as the gateway's own web page (emergencyPlan in web_page.h),
# so the app and the page always show the same order. See emergency_plan() below.
# Each entry gets a level for its color (like the page's pc / ph / pm / px):
#   "c" people inside, danger 1 or more    (in the hazard)
#   "h" people inside, danger 0.6 or more  (close to it)
#   "m" people inside, lower danger
#   "x" nobody inside (a hazard room to check or put out)
LEVEL_COLORS = {"c": RED, "h": "#f97316", "m": "#eab308", "x": GREY}
LEVEL_TEXT = {"c": TEXT, "h": BG, "m": BG, "x": TEXT}   # number color on the badge


def building_color(status):
    """NORMAL, DEGRADED or CRITICAL_<HAZARD> -> a color."""
    if status == "NORMAL":
        return GREEN
    if status == "DEGRADED":
        return ORANGE
    if status.startswith("CRITICAL") or status == "EMERGENCY":
        return RED
    return GREY


def find_floor(floors, number):
    """Find one floor's summary in the list from the gateway."""
    for info in floors:
        if info["floor"] == number:
            return info
    return None


def same_floor(a, b):
    """True when two floor numbers are the same floor (0, 0.0 and "0" all match)."""
    try:
        return int(float(a)) == int(float(b))
    except (TypeError, ValueError):
        return a == b


def room_position(room):
    """The room's (x, y) on its floor plan, or None when it has no position.
    Like the gateway's page, has_coords decides; if the gateway leaves has_coords
    out, a room with numbers in x and y counts as placed."""
    if room.get("has_coords") is False:
        return None
    try:
        return float(room["x"]), float(room["y"])
    except (KeyError, TypeError, ValueError):
        return None


def people_source_name(source):
    """Turn the gateway's 'people_source' text into plain words."""
    if source.startswith("people_count"):
        return "camera"
    if source == "ble_count":
        return "BLE devices"
    return "no data"


def ago_text(ms):
    """850 -> '850 ms', 12300 -> '12.3 s', 180000 -> '3 min' (like the web page)."""
    ms = ms or 0
    if ms < 1000:
        return f"{ms} ms"
    if ms < 60000:
        return f"{ms / 1000:.1f} s"
    return f"{round(ms / 60000)} min"


def number_text(value):
    """25.0 -> '25', 25.5 -> '25.5' (JavaScript prints numbers this way)."""
    return f"{value:g}" if isinstance(value, float) else str(value)


def hazard_profile(hazard):
    """What a hazard type does: its icon, which way it spreads, what to do there.
    spread: 'up' (fire, smoke), 'down' (water), 'floor' (stays on its floor),
    'none' (a panic button: only its own room, and one person needs help)."""
    hazard = str(hazard or "NONE")

    def has(pattern):
        return re.search(pattern, hazard) is not None

    if has(r"FIRE|FLAME|BURN"):
        return {"icon": "🔥", "spread": "up", "act": "EXTINGUISH", "person": False}
    if has(r"SMOKE"):
        return {"icon": "💨", "spread": "up", "act": "CHECK", "person": False}
    if has(r"GAS|^CO2?(_|$)|LPG|METHANE|TOXIC|CHEM"):
        return {"icon": "☣️", "spread": "floor", "act": "CHECK", "person": False}
    if has(r"FLOOD|WATER|LEAK"):
        return {"icon": "🌊", "spread": "down", "act": "CHECK", "person": False}
    if has(r"PANIC|SOS|HELP|MEDICAL|DURESS|BUTTON|ASSIST"):
        return {"icon": "🆘", "spread": "none", "act": "RESPOND", "person": True}
    if has(r"INTRU|BREAK|THREAT|ATTACK|WEAPON|SECURITY"):
        return {"icon": "🚨", "spread": "floor", "act": "CHECK", "person": False}
    return {"icon": "⚠️", "spread": "floor", "act": "CHECK", "person": False}


def emergency_plan(data):
    """The firefighters' rescue order, calculated like the gateway's web page.

    Returns None when no room reports a hazard. Otherwise:
      {"incidents": [...], "entries": [...]}   entries most urgent first.

    How it works:
    1. Rooms reporting the same hazard type form one incident. Its origin is the
       room that has reported it the longest (hazard_for_ms).
    2. Every room gets a danger value from the worst incident near it:
       in the hazard 1.0 (+0.3 for the origin); same floor 0.35-0.8 (closer on the
       plan = higher); other floors by how the hazard spreads (fire and smoke
       go up, water goes down, gas stays on its floor, a panic button only
       counts in its own room). Bigger incidents (more sensors) multiply it,
       up to x2. Heat (35 / 50 °C) and a sensor that went silent raise it.
    3. Occupied rooms always come before empty ones. Among occupied rooms the
       order is people x danger²; empty rooms are only listed when they report
       a hazard themselves (to check or put out), the origin first.
    """
    floor_names = {f["floor"]: f["floor_name"] for f in data["floors"]}

    def fl(number):
        return floor_names.get(number, f"floor {number}")

    # rooms without a usable position count as "not on the plan"
    rooms = []
    for r in data["rooms"]:
        r = dict(r)
        r["hazard"] = str(r.get("hazard") or "NONE")
        if r.get("x") is None or r.get("y") is None:
            r["has_coords"] = False
        rooms.append(r)
    hazard_rooms = [r for r in rooms if r["hazard"] != "NONE"]
    if not hazard_rooms:
        return None

    # 1. incidents: one per hazard type, the longest-running one first
    groups = {}
    for room in hazard_rooms:
        groups.setdefault(room["hazard"], []).append(room)
    incidents = []
    for hazard, members in groups.items():
        members.sort(key=lambda r: r.get("hazard_for_ms") or 0, reverse=True)
        temps = [r["temp_c"] for r in members if r.get("temp_c") is not None]
        incidents.append(
            {
                "type": hazard,
                "profile": hazard_profile(hazard),
                "rooms": members,
                "origin": members[0],
                "n": len(members),
                "floors": sorted({r["floor"] for r in members}),
                "tmax": max(temps) if temps else None,
            }
        )
    incidents.sort(key=lambda i: i["origin"].get("hazard_for_ms") or 0, reverse=True)

    # the size of each floor plan, from the rooms placed on it (to judge "close")
    extent = {}
    for r in rooms:
        if r.get("has_coords"):
            e = extent.setdefault(r["floor"], [1e9, 1e9, -1e9, -1e9])
            e[0] = min(e[0], r["x"])
            e[1] = min(e[1], r["y"])
            e[2] = max(e[2], r["x"])
            e[3] = max(e[3], r["y"])

    def span(floor):
        e = extent.get(floor)
        if e is None:
            return 800
        return max(300, math.hypot(e[2] - e[0], e[3] - e[1]))

    # 2. the danger of every room
    entries = []
    for r in rooms:
        danger = 0.0
        nearest = None
        why = []
        for inc in incidents:
            size = min(2, 1 + 0.15 * (inc["n"] - 1))   # more sensors = bigger incident
            spread = inc["profile"]["spread"]
            for h in inc["rooms"]:
                is_origin = h["room_id"] == inc["origin"]["room_id"]
                if h["room_id"] == r["room_id"]:
                    value = 1 + (0.3 if is_origin else 0)
                    if inc["profile"]["person"]:
                        reason = f"{inc['type']} pressed here - person needs help"
                    else:
                        reason = ("ORIGIN of " if is_origin else "IN ") + inc["type"]
                elif spread == "none":
                    continue   # a panic button does not endanger other rooms
                elif h["floor"] == r["floor"]:
                    if h.get("has_coords") and r.get("has_coords"):
                        distance = math.hypot(h["x"] - r["x"], h["y"] - r["y"])
                        closeness = max(0, 1 - distance / span(r["floor"]))
                        value = 0.35 + 0.45 * closeness
                        where = " next door" if closeness > 0.6 else " on this floor"
                        reason = f"{inc['type']}{where} ({h['room_name']})"
                    else:
                        value = 0.5
                        reason = f"{inc['type']} on this floor ({h['room_name']})"
                else:
                    df = r["floor"] - h["floor"]   # > 0: this room is above the hazard
                    n = abs(df)
                    floors_text = f"{n} floor" + ("s" if n > 1 else "")
                    if spread == "up":
                        value = {1: 0.45, 2: 0.3, -1: 0.2}.get(df, 0.1)
                        if df > 0:
                            reason = f"{inc['type']} {floors_text} below (smoke rises)"
                        else:
                            reason = f"{inc['type']} on {fl(h['floor'])}"
                    elif spread == "down":
                        value = {-1: 0.45, -2: 0.3, 1: 0.1}.get(df, 0.05)
                        if df < 0:
                            reason = f"{inc['type']} {floors_text} above (water flows down)"
                        else:
                            reason = f"{inc['type']} on {fl(h['floor'])}"
                    else:
                        value = 0.1
                        reason = f"{inc['type']} on {fl(h['floor'])}"
                value *= size
                if value > danger:
                    danger = value
                    nearest = reason
        if nearest:
            why.append(nearest)

        for inc in incidents:
            if inc["n"] > 1 and any(h["room_id"] == r["room_id"] for h in inc["rooms"]):
                why.append(f"{inc['n']} sensors report {inc['type']}")
                break

        if danger > 0:
            # heat and a silent sensor raise rooms a hazard already affects
            temp = r.get("temp_c")
            if temp is not None and temp >= 50:
                danger += 0.3
                why.append(f"{number_text(temp)} °C")
            elif temp is not None and temp >= 35:
                danger += 0.1
                why.append(f"{number_text(temp)} °C")
            if r.get("stale") and r.get("reported"):
                danger += 0.15
                why.append(
                    f"sensor silent {ago_text(r.get('last_seen_ago_ms'))}"
                    " - people count is last known"
                )
        danger = min(danger, 3)

        hazard = r.get("hazard", "NONE")
        people = r.get("people_count") or 0
        if hazard != "NONE" and hazard_profile(hazard)["person"] and people < 1:
            people = 1   # a pressed panic button means someone is there
        if hazard == "NONE" and (people == 0 or danger <= 0):
            continue   # empty, or not touched by any hazard: not on the list

        is_origin = any(inc["origin"]["room_id"] == r["room_id"] for inc in incidents)
        act = hazard_profile(hazard)["act"] if hazard != "NONE" else "CHECK"

        # 3. occupied rooms (1 000 000+) always rank above empty ones
        if people > 0:
            score = 1e6 + people * danger * danger * 100 + danger
            level = "c" if danger >= 1 else "h" if danger >= 0.6 else "m"
        else:
            score = danger * 100 + (50 if is_origin else 0)
            level = "x"

        entries.append(
            {
                "room": r,
                "danger": danger,
                "people": people,
                "why": why,
                "is_origin": is_origin,
                "act": act,
                "score": score,
                "level": level,
            }
        )

    entries.sort(key=lambda e: e["score"], reverse=True)
    return {"incidents": incidents, "entries": entries}


def incident_lines(incident, floor_names):
    """The three lines of an incident card, as on the web page."""
    def fl(number):
        return floor_names.get(number, f"floor {number}")

    origin = incident["origin"]
    n = incident["n"]
    title = (
        f"{incident['profile']['icon']} {incident['type']} · "
        + ", ".join(fl(f) for f in incident["floors"])
    )
    started = (
        f"Started in {origin['room_name']} ({fl(origin['floor'])}) "
        f"{ago_text(origin.get('hazard_for_ms'))} ago"
    )
    sensors = f"{n} sensor" + ("s" if n > 1 else "") + " reporting"
    if incident["tmax"] is not None:
        sensors += f" · max {number_text(incident['tmax'])} °C"
    return title, started, sensors


def svg_root_tag(svg_text):
    """The opening <svg ...> tag of the document, or None."""
    match = re.search(r"<svg\b[^>]*>", svg_text, flags=re.IGNORECASE)
    return match


def svg_size_attribute(tag, name):
    """A width or height attribute of the <svg> tag as a number ('1200', '1200px').
    Not 'stroke-width' and the like; sizes in % or mm are not usable here."""
    match = re.search(
        r'(?<![\w-])' + name + r'\s*=\s*["\']\s*([0-9]*\.?[0-9]+)\s*(px)?\s*["\']', tag
    )
    if match:
        value = float(match.group(1))
        if value > 0:
            return value
    return None


def read_viewbox(svg_text):
    """The SVG's coordinate area: [min_x, min_y, width, height].
    Like the gateway's web page: the viewBox, or else 0 0 width height,
    or else 800 x 600. The rooms' x and y are positions in this area."""
    root = svg_root_tag(svg_text)
    if root is None:
        return list(DEFAULT_VIEWBOX)
    tag = root.group(0)
    match = re.search(r'viewBox\s*=\s*["\']([^"\']+)["\']', tag)
    if match:
        try:
            numbers = [float(n) for n in re.split(r"[\s,]+", match.group(1).strip())]
            if len(numbers) == 4 and numbers[2] > 0 and numbers[3] > 0:
                return numbers
        except ValueError:
            pass
    width = svg_size_attribute(tag, "width")
    height = svg_size_attribute(tag, "height")
    if width and height:
        return [0.0, 0.0, width, height]
    return list(DEFAULT_VIEWBOX)


def with_viewbox(svg_bytes, viewbox):
    """Make sure the SVG has a viewBox, so it is stretched to fill the plan box.
    Without one, Flutter draws the SVG at its own width and height in the corner,
    and the room labels no longer line up with it."""
    text = svg_bytes.decode("utf-8", errors="ignore")
    root = svg_root_tag(text)
    if root is None or re.search(r"viewBox\s*=", root.group(0)):
        return svg_bytes
    numbers = " ".join(f"{n:g}" for n in viewbox)
    tag = root.group(0)
    new_tag = tag[:4] + f' viewBox="{numbers}" preserveAspectRatio="none"' + tag[4:]
    return (text[: root.start()] + new_tag + text[root.end():]).encode("utf-8")


def download_status():
    response = requests.get(GATEWAY + "/api/status", timeout=3)
    response.raise_for_status()
    return response.json()


def download_map(floor):
    response = requests.get(GATEWAY + "/api/map", params={"floor": floor}, timeout=5)
    response.raise_for_status()
    return response.content


def download_room(room_id):
    response = requests.get(GATEWAY + f"/api/rooms/{room_id}", timeout=3)
    response.raise_for_status()
    return response.json()


def download_capture(url):
    """Ask the room's camera for a new picture and return its bytes (JPEG or PNG)."""
    separator = "&" if "?" in url else "?"
    # the time in the address makes sure no cache hands back an old picture
    response = requests.get(
        f"{url}{separator}t={int(time.time() * 1000)}", timeout=CAMERA_TIMEOUT
    )
    response.raise_for_status()
    picture = response.content
    is_jpeg = picture[:2] == b"\xff\xd8"
    is_png = picture[:8] == b"\x89PNG\r\n\x1a\n"
    if not (is_jpeg or is_png):
        raise ValueError(f"the camera did not send a picture ({len(picture)} bytes)")
    return picture


def main(page: ft.Page):
    page.padding = 0
    page.bgcolor = BG

    # compact = the narrow-screen layout (floor strip on top, sheets from the bottom)
    ui = {"compact": False}
    # the size of the screen in logical pixels (handle_resize keeps it up to date)
    size = {"w": 800.0, "h": 600.0, "from_event": False}

    def read_page_size():
        """Ask Flet for the current window size (used at the start and as a fallback)."""
        width = page.width
        height = page.height
        if not width or not height:
            try:
                width = page.window.width
                height = page.window.height
            except Exception:
                pass
        return width or 800, height or 600

    # Sizes are fixed: they do not grow or shrink with the window.
    # px() is for the app's own parts, lpx() for the room labels on the plan.
    def px(value):
        return value

    def lpx(value):
        return value

    selected = {"floor": None}    # the number of the floor that is open
    latest = {"data": None}       # the last status we received
    plans = {}                    # floor number -> {"version", "bytes", "viewbox"}
    floor_sig = {"value": None}   # tells us when the floor list must be redrawn
    details = {"room_id": None, "tick": 0, "result": None}   # the open details panel
    # the camera picture of the open room
    # "asked" turns True once the picture for the open room has been requested;
    # "opening" counts the openings, so a late picture from an earlier one is ignored
    camera = {"asked": False, "opening": 0}

    # ---------- small building blocks ----------
    def make_chip(label, value, color=TEXT):
        """A small rounded box like  'People 12'."""
        return ft.Container(
            content=ft.Row(
                [
                    ft.Text(label, size=px(11), color=MUTED),
                    ft.Text(str(value), size=px(13), weight=ft.FontWeight.BOLD, color=color),
                ],
                spacing=px(6),
                tight=True,
            ),
            bgcolor=CARD,
            padding=px(8),
            border_radius=px(16),
        )

    def detail_row(label, value, color=TEXT):
        """One line of the details panel:  'Floor ........ 1'."""
        return ft.Row(
            [
                ft.Text(label, size=px(12), color=MUTED),
                ft.Text(
                    str(value),
                    size=px(12),
                    weight=ft.FontWeight.BOLD,
                    color=color,
                    text_align=ft.TextAlign.RIGHT,
                    expand=True,
                ),
            ],
            spacing=px(8),
        )

    # ---------- the plan area ----------
    # Inside a Stack "expand" does nothing, so both layers are pinned to all four
    # edges of the plan box: they always have exactly its size, however big it gets.
    map_holder = ft.Container(left=0, top=0, right=0, bottom=0, bgcolor="#eef1f5")
    layer = ft.Stack(left=0, top=0, right=0, bottom=0)

    plan_box = ft.Container(
        content=ft.Stack(controls=[map_holder, layer]),
        border_radius=12,
        clip_behavior=ft.ClipBehavior.ANTI_ALIAS,
    )
    plan_area = ft.Container(
        content=plan_box,
        alignment=ft.Alignment.CENTER,
        expand=True,
        padding=PLAN_PADDING,
        bgcolor=BG,
    )

    # ---------- the top bar ----------
    status_pill_text = ft.Text("CONNECTING", size=12, weight=ft.FontWeight.BOLD, color=TEXT)
    status_pill = ft.Container(
        content=status_pill_text, bgcolor=GREY, padding=8, border_radius=16
    )
    status_chips = ft.Row(
        spacing=8,
        expand=True,
        scroll=ft.ScrollMode.AUTO,
        vertical_alignment=ft.CrossAxisAlignment.CENTER,
    )
    status_bar = ft.Container(
        content=ft.Row(
            [status_pill, status_chips],
            spacing=10,
            vertical_alignment=ft.CrossAxisAlignment.CENTER,
        ),
        height=STATUS_HEIGHT,
        padding=8,
        bgcolor=PANEL,
    )

    # ---------- the room details panel (opens when you tap a room) ----------
    details_title = ft.Text(
        "", size=16, weight=ft.FontWeight.BOLD, color=TEXT, expand=True,
        max_lines=1, overflow=ft.TextOverflow.ELLIPSIS,
    )
    details_close_text = ft.Text("✕", size=16, color=TEXT)
    details_close = ft.Container(
        content=details_close_text,
        padding=6,
        border_radius=8,
        bgcolor=CARD,
        on_click=lambda e: close_details(),
    )
    details_camera = ft.Container(
        height=160,
        bgcolor=CARD,
        border_radius=8,
        clip_behavior=ft.ClipBehavior.ANTI_ALIAS,
        alignment=ft.Alignment.CENTER,
    )
    details_camera_note = ft.Text("", size=11, color=MUTED)   # "Taken 11:42:05" or an error
    details_info = ft.Column(spacing=6)
    details_box = ft.Container(
        content=ft.Column(
            [
                ft.Row([details_title, details_close]),
                details_camera,
                details_camera_note,
                details_info,
            ],
            spacing=10,
            scroll=ft.ScrollMode.AUTO,
        ),
        width=DETAILS_WIDTH,
        padding=12,
        bgcolor=PANEL,
        border_radius=12,
    )
    details_overlay = ft.Container(
        content=details_box,
        alignment=ft.Alignment.CENTER_RIGHT,
        padding=PLAN_PADDING,
        expand=True,
        visible=False,
    )

    # ---------- the floor list: a column on the left, or a strip along the top ----------
    floor_column = ft.Column(spacing=6)
    floor_title = ft.Text("FLOORS", size=11, weight=ft.FontWeight.BOLD, color=MUTED)
    floor_panel = ft.Container(
        content=ft.Column([floor_title, floor_column], spacing=10, scroll=ft.ScrollMode.AUTO),
        width=PANEL_WIDTH,
        padding=8,
        bgcolor=PANEL,
    )

    floor_row = ft.Row(
        spacing=8,
        scroll=ft.ScrollMode.AUTO,
        expand=True,
        vertical_alignment=ft.CrossAxisAlignment.CENTER,
    )

    # on narrow screens this button opens the priority list as a sheet
    priority_button_text = ft.Text("Priority", size=13, weight=ft.FontWeight.BOLD, color=TEXT)
    priority_button = ft.Container(
        content=priority_button_text,
        bgcolor=CARD,
        padding=10,
        border_radius=10,
        on_click=lambda e: toggle_priority_sheet(),
    )
    floor_strip = ft.Container(
        content=ft.Row(
            [priority_button, floor_row],
            spacing=8,
            vertical_alignment=ft.CrossAxisAlignment.CENTER,
        ),
        height=STRIP_HEIGHT,
        padding=6,
        bgcolor=PANEL,
        visible=False,
    )

    # ---------- the priority list: a column on the right, or a sheet (narrow screens) ----------
    ranks = {}   # room_id -> its place in the emergency list (shown on the map labels too)
    priority_title = ft.Text(
        "EMERGENCY PRIORITY", size=11, weight=ft.FontWeight.BOLD, color=MUTED
    )
    priority_count = ft.Text("", size=11, color=MUTED)
    priority_column = ft.Column(spacing=6)
    priority_panel = ft.Container(
        content=ft.Column(
            [ft.Row([priority_title, priority_count], spacing=6, wrap=True), priority_column],
            spacing=10,
            scroll=ft.ScrollMode.AUTO,
        ),
        width=PRIORITY_WIDTH,
        padding=8,
        bgcolor=PANEL,
    )

    priority_sheet_title = ft.Text(
        "EMERGENCY PRIORITY", size=13, weight=ft.FontWeight.BOLD, color=TEXT, expand=True
    )
    priority_sheet_close_text = ft.Text("✕", size=16, color=TEXT)
    priority_sheet_close = ft.Container(
        content=priority_sheet_close_text,
        padding=6,
        border_radius=8,
        bgcolor=CARD,
        on_click=lambda e: toggle_priority_sheet(),
    )
    priority_sheet_column = ft.Column(spacing=6)
    priority_sheet_box = ft.Container(
        content=ft.Column(
            [ft.Row([priority_sheet_title, priority_sheet_close]), priority_sheet_column],
            spacing=10,
            scroll=ft.ScrollMode.AUTO,
        ),
        padding=12,
        bgcolor=PANEL,
        border_radius=12,
    )
    priority_overlay = ft.Container(
        content=priority_sheet_box,
        alignment=ft.Alignment.BOTTOM_CENTER,
        padding=PLAN_PADDING,
        expand=True,
        visible=False,
    )

    def make_incident_card(incident, floor_names):
        title, started, sensors = incident_lines(incident, floor_names)
        return ft.Container(
            content=ft.Column(
                [
                    ft.Text(title, size=px(13), weight=ft.FontWeight.BOLD, color=RED),
                    ft.Text(started, size=px(11), color=TEXT),
                    ft.Text(sensors, size=px(11), color=MUTED),
                ],
                spacing=px(2),
                tight=True,
            ),
            bgcolor="#3a1d22",
            padding=px(8),
            border_radius=px(8),
        )

    def make_priority_item(rank, entry, floor_names):
        room = entry["room"]
        color = LEVEL_COLORS[entry["level"]]
        floor_name = floor_names.get(room["floor"], f"floor {room['floor']}")
        if not room.get("has_coords"):
            floor_name += " · not on map"
        # people to reach; "~" = last known count (the sensor went silent)
        if entry["people"] > 0:
            right = ("~" if room.get("stale") else "") + f"{entry['people']} 👤"
        else:
            right = entry["act"] if entry["is_origin"] else "CHECK"

        badge = ft.Container(
            content=ft.Text(
                f"#{rank}", size=px(11), weight=ft.FontWeight.BOLD,
                color=LEVEL_TEXT[entry["level"]],
            ),
            width=px(30),
            height=px(24),
            border_radius=px(8),
            bgcolor=color,
            alignment=ft.Alignment.CENTER,
        )
        lines = [
            ft.Text(
                room["room_name"], size=px(13), weight=ft.FontWeight.BOLD, color=TEXT,
                max_lines=1, overflow=ft.TextOverflow.ELLIPSIS,
            ),
            ft.Text(floor_name, size=px(11), color=MUTED),
        ]
        if entry["why"]:
            lines.append(ft.Text(" · ".join(entry["why"]), size=px(11), color=color))
        return ft.Container(
            content=ft.Row(
                [
                    badge,
                    ft.Column(lines, spacing=px(2), tight=True, expand=True),
                    ft.Text(right, size=px(13), weight=ft.FontWeight.BOLD, color=TEXT),
                ],
                spacing=px(8),
                vertical_alignment=ft.CrossAxisAlignment.START,
            ),
            bgcolor=CARD,
            padding=px(8),
            border_radius=px(10),
            on_click=lambda e, r=room: go_to_room(r),
        )

    def fill_priority(column, plan, floor_names):
        column.controls.clear()
        if plan is None:
            column.controls.append(
                ft.Text("No emergency: no room reports a hazard.", size=px(12), color=MUTED)
            )
            return
        for incident in plan["incidents"]:
            column.controls.append(make_incident_card(incident, floor_names))
        to_reach = sum(e["people"] for e in plan["entries"] if e["people"] > 0)
        column.controls.append(
            ft.Text(
                f"{to_reach} people to reach · priority order:",
                size=px(12), weight=ft.FontWeight.BOLD, color=TEXT,
            )
        )
        for rank, entry in enumerate(plan["entries"], start=1):
            column.controls.append(make_priority_item(rank, entry, floor_names))
        column.controls.append(
            ft.Text(
                "Occupied rooms first, ordered by people × danger². "
                "~ = last known count (sensor silent). Tap an entry to open the room.",
                size=px(10), color=MUTED,
            )
        )

    def refresh_priority():
        """Rebuild the emergency priority list from the latest status (all floors)."""
        ranks.clear()
        data = latest["data"]
        if data is None:
            priority_column.controls.clear()
            priority_sheet_column.controls.clear()
            return
        floor_names = {f["floor"]: f["floor_name"] for f in data["floors"]}
        plan = emergency_plan(data)
        if plan is not None:
            for rank, entry in enumerate(plan["entries"], start=1):
                ranks[entry["room"]["room_id"]] = rank

        emergency = plan is not None
        count = len(plan["entries"]) if emergency else 0
        priority_count.value = f"{count} room(s)" if emergency else "no emergency"
        priority_count.color = RED if emergency else MUTED
        priority_button_text.value = f"Priority ({count})" if emergency else "Priority"
        priority_button.bgcolor = RED if emergency else CARD

        fill_priority(priority_column, plan, floor_names)
        fill_priority(priority_sheet_column, plan, floor_names)

    def toggle_priority_sheet():
        opening = not priority_overlay.visible
        priority_overlay.visible = opening
        if opening:
            # the two sheets would cover each other: close the details
            details["room_id"] = None
            details["result"] = None
            reset_camera()
            details_overlay.visible = False
        page.update()

    def go_to_room(room):
        """A room in the priority list was tapped: open its floor and its details."""
        priority_overlay.visible = False
        if not same_floor(room["floor"], selected["floor"]):
            select_floor(room["floor"])
        open_details(room["room_id"])

    def make_floor_button(info, wide):
        number = info["floor"]
        is_selected = number == selected["floor"]
        has_alert = info["active_alerts"] > 0

        # a small dot that turns red when this floor has a hazard
        dot = ft.Container(
            width=px(10), height=px(10), border_radius=px(5),
            bgcolor=RED if has_alert else OFF,
        )
        name = ft.Text(
            info["floor_name"],
            size=px(13),
            color=TEXT,
            weight=ft.FontWeight.BOLD if is_selected else ft.FontWeight.NORMAL,
            expand=wide,
            max_lines=2 if wide else 1,
            overflow=ft.TextOverflow.ELLIPSIS,
        )
        return ft.Container(
            content=ft.Row([dot, name], spacing=px(8), tight=not wide),
            bgcolor=ACCENT if is_selected else CARD,
            padding=px(10),
            border_radius=px(10),
            on_click=lambda e, n=number: select_floor(n),
        )

    def refresh_floor_buttons():
        floor_column.controls.clear()
        floor_row.controls.clear()
        data = latest["data"]
        if data is None:
            return
        for info in data["floors"]:
            floor_column.controls.append(make_floor_button(info, True))
            floor_row.controls.append(make_floor_button(info, False))

    # ---------- the layout that follows the screen ----------
    def update_scale():
        """Only picks the layout; the sizes of things stay the same."""
        ui["compact"] = size["w"] < COMPACT_BELOW

    def apply_layout():
        """Set every size, and pick the layout."""
        compact = ui["compact"]
        width = page.width or 800
        height = page.height or 600

        status_bar.height = px(STATUS_HEIGHT)
        status_bar.padding = px(8)
        status_pill_text.size = px(12)
        status_pill.padding = px(8)
        status_pill.border_radius = px(16)
        status_chips.spacing = px(8)

        plan_area.padding = px(PLAN_PADDING)
        plan_box.border_radius = px(12)

        floor_panel.visible = not compact
        floor_panel.width = px(PANEL_WIDTH)
        floor_panel.padding = px(8)
        floor_title.size = px(11)
        floor_strip.visible = compact
        floor_strip.height = px(STRIP_HEIGHT)
        floor_strip.padding = px(6)
        priority_button_text.size = px(13)
        priority_button.padding = px(10)
        priority_button.border_radius = px(10)

        priority_panel.visible = not compact
        priority_panel.width = px(PRIORITY_WIDTH)
        priority_panel.padding = px(8)
        priority_title.size = px(11)
        priority_count.size = px(11)
        priority_sheet_title.size = px(13)
        priority_sheet_close_text.size = px(16)
        priority_sheet_close.padding = px(6)
        priority_sheet_box.padding = px(12)
        priority_sheet_box.width = max(width - 2 * px(PLAN_PADDING), 100)
        priority_sheet_box.height = height * 0.6
        priority_overlay.padding = px(PLAN_PADDING)
        if not compact:
            priority_overlay.visible = False   # the list is on the right instead

        details_title.size = px(16)
        details_close_text.size = px(16)
        details_close.padding = px(6)
        details_camera_note.size = px(11)
        details_box.padding = px(12)
        details_overlay.padding = px(PLAN_PADDING)
        if compact:
            # a sheet along the bottom
            details_overlay.alignment = ft.Alignment.BOTTOM_CENTER
            details_box.width = max(width - 2 * px(PLAN_PADDING), 100)
            details_box.height = height * 0.5
            details_camera.height = px(120)
        else:
            # a panel on the right
            details_overlay.alignment = ft.Alignment.CENTER_RIGHT
            details_box.width = min(px(DETAILS_WIDTH), width * 0.45)
            details_box.height = None
            details_camera.height = px(160)

    # ---------- map and rooms ----------
    def current_viewbox():
        plan = plans.get(selected["floor"])
        if plan is None:
            return DEFAULT_VIEWBOX
        return plan["viewbox"]

    def safe_insets():
        """Space taken by the notch and system bars: (left+right, top+bottom)."""
        try:
            p = page.media.padding
            return p.left + p.right, p.top + p.bottom
        except Exception:
            return 0, 0

    def resize_plan():
        """Make plan_box the biggest box with the plan's shape that fits the screen."""
        _, _, plan_w, plan_h = current_viewbox()
        inset_x, inset_y = safe_insets()
        pad = px(PLAN_PADDING)
        free_w = size["w"] - inset_x - EXTRA_MARGIN - 2 * pad
        free_h = size["h"] - inset_y - EXTRA_MARGIN - px(STATUS_HEIGHT) - 2 * pad
        if ui["compact"]:
            free_h -= px(STRIP_HEIGHT)     # the floor strip is above the plan
        else:
            free_w -= px(PANEL_WIDTH)      # the floor list is beside the plan
            free_w -= px(PRIORITY_WIDTH)   # and the priority list on the other side
        free_w = max(free_w, 1)
        free_h = max(free_h, 1)

        ratio = plan_w / plan_h
        if free_w / free_h > ratio:
            # the free area is wider than the plan: the height is the limit
            box_h = free_h
            box_w = free_h * ratio
        else:
            # the free area is taller than the plan: the width is the limit
            box_w = free_w
            box_h = free_w / ratio

        plan_box.width = box_w
        plan_box.height = box_h

        # the picture gets the box's size too; on its own it would stop growing
        # at the SVG's own width and height
        picture = map_holder.content
        if isinstance(picture, ft.Image):
            picture.width = box_w
            picture.height = box_h

    def set_map():
        resize_plan()
        plan = plans.get(selected["floor"])
        if plan is None:
            map_holder.content = None   # not downloaded yet
            return

        map_holder.content = ft.Image(
            src=plan["bytes"],
            fit=ft.BoxFit.FILL,
            width=plan_box.width,
            height=plan_box.height,
            error_content=ft.Text("The floor plan could not be drawn", color=BG),
        )

    def make_label(room):
        state = room.get("state") or "UNKNOWN"
        color = STATE_COLORS.get(state, GREY)
        people = room.get("people_count") or 0

        if state == "UNKNOWN":
            seconds = int(room.get("last_seen_ago_ms") or 0) // 1000
            main_text = "no data"
            main_size = 14
            small_text = f"last seen {seconds}s ago"
            small_color = MUTED
        elif state == "BLOCKED":
            main_text = str(people)
            main_size = 22
            small_text = str(room.get("hazard") or "")
            small_color = color
        else:
            main_text = str(people)
            main_size = 22
            small_text = ""
            small_color = MUTED

        name_line = ft.Text(
            str(room.get("room_name") or room.get("node_id") or room.get("room_id")),
            size=lpx(11), color=MUTED,
        )
        rank = ranks.get(room.get("room_id"))
        if rank is not None:
            # its place in the emergency priority list, as on the gateway's map
            name_line = ft.Row(
                [
                    ft.Text(f"#{rank}", size=lpx(11), weight=ft.FontWeight.BOLD, color=RED),
                    name_line,
                ],
                spacing=lpx(4),
                tight=True,
            )
        lines = [
            ft.Container(width=lpx(36), height=lpx(4), bgcolor=color, border_radius=lpx(2)),
            name_line,
            ft.Text(main_text, size=lpx(main_size), weight=ft.FontWeight.BOLD, color=TEXT),
        ]
        if small_text:
            lines.append(
                ft.Text(small_text, size=lpx(11), weight=ft.FontWeight.BOLD, color=small_color)
            )

        # temperature and humidity on one small line, when the node reports them
        readings = []
        if room.get("has_temp") and room.get("temp_c") is not None:
            readings.append(f"{room['temp_c']:.1f} °C")
        if room.get("has_hum") and room.get("hum_pct") is not None:
            readings.append(f"{room['hum_pct']:.0f} %")
        if readings:
            lines.append(
                ft.Text(
                    " · ".join(readings),
                    size=lpx(11),
                    color=RED if state == "BLOCKED" else MUTED,
                )
            )

        return ft.Container(
            content=ft.Column(
                lines,
                spacing=lpx(2),
                tight=True,
                horizontal_alignment=ft.CrossAxisAlignment.CENTER,
            ),
            bgcolor=CARD,
            padding=lpx(8),
            border_radius=lpx(10),
            on_click=lambda e, rid=room["room_id"]: open_details(rid),
        )

    def plan_note(data, floor_number, not_placed, moved_inside):
        """A box at the bottom of the plan: rooms of this floor that have no position
        (tap one to open it), or which floors have rooms when this one has none."""
        on_floor = [r for r in data["rooms"] if same_floor(r.get("floor"), floor_number)]
        items = []
        if not on_floor:
            counts = {}
            for r in data["rooms"]:
                counts[r.get("floor")] = counts.get(r.get("floor"), 0) + 1
            names = {f["floor"]: f["floor_name"] for f in data["floors"]}
            where = ", ".join(
                f"{names.get(n, f'floor {n}')} ({c})" for n, c in sorted(
                    counts.items(), key=lambda item: str(item[0])
                )
            )
            text = "No rooms on this floor."
            if where:
                text += f" Rooms are on: {where}"
            items.append(ft.Text(text, size=px(12), color=TEXT))
        if not_placed:
            items.append(ft.Text("Not on the plan:", size=px(12), color=MUTED))
            for room in not_placed:
                items.append(
                    ft.Container(
                        content=ft.Text(
                            f"{room.get('room_name', room.get('room_id'))} · "
                            f"{room.get('people_count') or 0} 👤",
                            size=px(12), color=TEXT,
                        ),
                        bgcolor=CARD,
                        padding=px(6),
                        border_radius=px(8),
                        on_click=lambda e, rid=room["room_id"]: open_details(rid),
                    )
                )
        if moved_inside:
            items.append(
                ft.Text(
                    f"{moved_inside} room(s) have a position outside this plan; "
                    "they are shown at its edge.",
                    size=px(11), color=ORANGE,
                )
            )
        if not items:
            return None
        return ft.Container(
            content=ft.Row(
                items, wrap=True, spacing=px(6), run_spacing=px(6),
                vertical_alignment=ft.CrossAxisAlignment.CENTER,
            ),
            left=px(8),
            right=px(8),
            bottom=px(8),
            padding=px(8),
            bgcolor=PANEL,
            border_radius=px(10),
        )

    def show_rooms():
        data = latest["data"]
        floor_number = selected["floor"]
        if data is None or floor_number is None:
            return

        # covers all floors, so it is built before the floor check; a problem here
        # must never stop the room labels from being drawn
        try:
            refresh_priority()
        except Exception as error:
            ranks.clear()
            for column in (priority_column, priority_sheet_column):
                column.controls.clear()
                column.controls.append(
                    ft.Text(
                        f"The priority could not be calculated: {error!r}",
                        size=px(11), color=ORANGE,
                    )
                )

        info = find_floor(data["floors"], floor_number)
        if info is None:
            return

        # redraw the floor list only when something in it changed
        signature = (
            floor_number,
            tuple((f["floor"], f["floor_name"], f["active_alerts"] > 0) for f in data["floors"]),
        )
        if signature != floor_sig["value"]:
            floor_sig["value"] = signature
            refresh_floor_buttons()

        min_x, min_y, width, height = current_viewbox()
        box_w = plan_box.width or 800
        box_h = plan_box.height or 600
        slot_w = lpx(220)   # each label sits in an invisible slot centered on its point
        slot_h = lpx(140)

        layer.controls.clear()
        not_placed = []     # rooms of this floor without a position
        moved_inside = 0    # rooms whose position was outside the plan
        for room in data["rooms"]:
            if not same_floor(room.get("floor"), floor_number):
                continue  # this room is on another floor
            position = room_position(room)
            if position is None:
                not_placed.append(room)
                continue

            # position in the SVG -> position in pixels inside the plan box
            center_x = (position[0] - min_x) / width * box_w
            center_y = (position[1] - min_y) / height * box_h
            # a position outside the plan is pulled to its edge, so the room still shows
            inside_x = min(max(center_x, 0), box_w)
            inside_y = min(max(center_y, 0), box_h)
            if (inside_x, inside_y) != (center_x, center_y):
                moved_inside += 1
            layer.controls.append(
                ft.Container(
                    content=make_label(room),
                    left=inside_x - slot_w / 2,
                    top=inside_y - slot_h / 2,
                    width=slot_w,
                    height=slot_h,
                    alignment=ft.Alignment.CENTER,
                )
            )

        note = plan_note(data, floor_number, not_placed, moved_inside)
        if note is not None:
            layer.controls.append(note)

        # the top bar
        building = data["building_status"]
        status_pill_text.value = building.replace("_", " ")
        status_pill.bgcolor = building_color(building)

        status_chips.controls.clear()
        status_chips.controls.append(
            ft.Text(info["floor_name"], size=px(14), weight=ft.FontWeight.BOLD, color=TEXT)
        )
        if data.get("alert_floors"):
            numbers = ", ".join(str(n) for n in data["alert_floors"])
            status_chips.controls.append(make_chip("Alert on floor", numbers, RED))
        status_chips.controls.append(make_chip("People", info["floor_people"]))
        status_chips.controls.append(
            make_chip("Alerts", info["active_alerts"], RED if info["active_alerts"] else TEXT)
        )
        if info["unaccounted_people"]:
            status_chips.controls.append(
                make_chip("Unaccounted", info["unaccounted_people"], ORANGE)
            )
        not_placed = info["node_count"] - info["placed_nodes"]
        if not_placed > 0:
            status_chips.controls.append(make_chip("Not placed", not_placed, MUTED))
        if info.get("max_temp_c") is not None:
            hot = info["floor_status"].startswith("CRITICAL")
            status_chips.controls.append(
                make_chip("Max temp", f"{info['max_temp_c']:.1f} °C", RED if hot else TEXT)
            )

    def select_floor(number):
        selected["floor"] = number
        set_map()
        refresh_floor_buttons()
        show_rooms()   # redraw at once with the data we already have
        page.update()

    # ---------- the details panel: open, close, fill ----------
    def reset_camera():
        """Forget the picture of the previous room, so the next opening takes a new one."""
        camera["asked"] = False
        camera["opening"] += 1
        details_camera.content = None
        details_camera_note.value = ""

    def open_details(room_id):
        details["room_id"] = room_id
        details["tick"] = 0
        details["result"] = None
        details_title.value = "Loading..."
        details_info.controls.clear()
        reset_camera()
        details_overlay.visible = True
        page.update()
        page.run_task(update_details)   # fetch the details (and a picture) right away

    def close_details():
        details["room_id"] = None
        details["result"] = None
        reset_camera()
        details_overlay.visible = False
        page.update()

    def render_details():
        """Fill the details panel from the last answer (also used after a resize)."""
        result = details["result"]
        if result is None:
            return

        room = result["room"]
        internal = result.get("internal", {})

        details_title.value = room["room_name"]

        temp = "-"
        if room.get("has_temp") and room.get("temp_c") is not None:
            temp = f"{room['temp_c']:.1f} °C"
        hum = "-"
        if room.get("has_hum") and room.get("hum_pct") is not None:
            hum = f"{room['hum_pct']:.0f} %"
        ble = room.get("ble_devices")
        source = people_source_name(internal.get("people_source", ""))
        hazard = room["hazard"]

        details_info.controls.clear()
        details_info.controls.extend(
            [
                detail_row("Floor", room["floor"]),
                detail_row("People", f"{room['people_count']}  ({source})"),
                detail_row("BLE devices", "-" if ble is None else ble),
                detail_row("Temperature", temp),
                detail_row("Humidity", hum),
                detail_row("Hazard", hazard, RED if hazard != "NONE" else TEXT),
                detail_row("State", room["state"], STATE_COLORS.get(room["state"], TEXT)),
                detail_row("Last seen", f"{room['last_seen_ago_ms'] // 1000} s ago"),
            ]
        )

    async def update_details():
        room_id = details["room_id"]
        if room_id is None:
            return

        try:
            result = await asyncio.to_thread(download_room, room_id)
        except Exception as error:
            if details["room_id"] == room_id:
                details["result"] = None
                details_info.controls.clear()
                details_info.controls.append(
                    ft.Text(f"Could not load details: {error}", size=px(11), color=MUTED)
                )
                page.update()
            return

        if details["room_id"] != room_id:
            return  # the panel was closed or another room was opened meanwhile

        details["result"] = result
        render_details()

        # the camera picture comes straight from the node, not through the gateway
        url = result.get("internal", {}).get("capture_url")
        if url:
            if not camera["asked"]:
                # only once per opening; the details below keep updating without new pictures
                camera["asked"] = True
                # in the background, so a slow camera does not hold up the rest of the app
                page.run_task(take_picture, url, camera["opening"])
        else:
            details_camera.content = ft.Text(
                "No camera for this room", size=px(12), color=MUTED
            )
            details_camera_note.value = ""

        page.update()

    async def take_picture(url, opening):
        """Ask the room's camera for one picture and show it in the details panel."""
        details_camera.content = ft.Column(
            [
                ft.ProgressRing(width=px(24), height=px(24), stroke_width=2),
                ft.Text("Taking a picture...", size=px(12), color=MUTED),
            ],
            horizontal_alignment=ft.CrossAxisAlignment.CENTER,
            alignment=ft.MainAxisAlignment.CENTER,
            tight=True,
        )
        details_camera_note.value = ""
        page.update()
        try:
            picture = await asyncio.to_thread(download_capture, url)
        except Exception as error:
            if camera["opening"] == opening:
                details_camera.content = ft.Text("No camera picture", size=px(12), color=MUTED)
                details_camera_note.value = f"Camera error: {error}  (reopen the room to try again)"
                details_camera_note.color = ORANGE
                page.update()
            return

        if camera["opening"] != opening:
            return  # the panel was closed or another room was opened meanwhile

        details_camera.content = ft.Image(
            src=picture,
            fit=ft.BoxFit.CONTAIN,
            error_content=ft.Text("The picture could not be shown", size=px(12), color=MUTED),
        )
        details_camera_note.value = "Taken " + time.strftime("%H:%M:%S")
        details_camera_note.color = MUTED
        page.update()

    # ---------- the update loop ----------
    async def poll():
        while True:
            if not size["from_event"]:
                # no resize event has arrived: check the window size ourselves
                new_w, new_h = read_page_size()
                if abs(new_w - size["w"]) > 1 or abs(new_h - size["h"]) > 1:
                    handle_resize(None)
            try:
                data = await asyncio.to_thread(download_status)
                latest["data"] = data

                numbers = [f["floor"] for f in data["floors"]]
                if not numbers:
                    raise ValueError("the gateway reports no floors")

                # first start, or the open floor was removed: pick floor 0 (or the first)
                if selected["floor"] not in numbers:
                    selected["floor"] = 0 if 0 in numbers else numbers[0]
                    set_map()

                # download this floor's plan only when it is missing or has changed
                floor_number = selected["floor"]
                info = find_floor(data["floors"], floor_number)
                plan = plans.get(floor_number)
                if plan is None or plan["version"] != info["map_version"]:
                    svg_bytes = await asyncio.to_thread(download_map, floor_number)
                    viewbox = read_viewbox(svg_bytes.decode("utf-8", errors="ignore"))
                    plans[floor_number] = {
                        "version": info["map_version"],
                        "bytes": with_viewbox(svg_bytes, viewbox),
                        "viewbox": viewbox,
                    }
                    set_map()

                show_rooms()
            except Exception as error:
                status_pill_text.value = "OFFLINE"
                status_pill.bgcolor = GREY
                status_chips.controls.clear()
                status_chips.controls.append(
                    ft.Text(
                        f"No connection: {error}",
                        size=px(11),
                        color=MUTED,
                        max_lines=1,
                        overflow=ft.TextOverflow.ELLIPSIS,
                    )
                )
            page.update()

            await update_details()   # keeps an open details panel fresh
            await asyncio.sleep(1)

    # ---------- put it all on screen ----------
    right_column = ft.Column(
        expand=True,
        spacing=0,
        controls=[
            status_bar,
            ft.Stack(expand=True, controls=[plan_area, details_overlay, priority_overlay]),
        ],
    )

    page.add(
        ft.SafeArea(
            expand=True,
            content=ft.Column(
                expand=True,
                spacing=0,
                controls=[
                    floor_strip,   # only visible on narrow screens
                    ft.Row(
                        expand=True,
                        spacing=0,
                        vertical_alignment=ft.CrossAxisAlignment.STRETCH,
                        # the side panels only show on wide screens
                        controls=[floor_panel, right_column, priority_panel],
                    ),
                ],
            ),
        )
    )

    def handle_resize(e):
        """The window or the phone changed size: recalculate and redraw everything."""
        if e is not None and getattr(e, "width", None) and getattr(e, "height", None):
            size["w"] = e.width      # the event carries the new size
            size["h"] = e.height
            size["from_event"] = True
        elif not size["from_event"]:
            size["w"], size["h"] = read_page_size()
        update_scale()
        apply_layout()
        resize_plan()
        refresh_floor_buttons()
        show_rooms()
        render_details()
        page.update()

    page.on_resize = handle_resize
    handle_resize(None)   # fit everything once at the start

    page.run_task(poll)


if __name__ == "__main__":
    ft.run(main)