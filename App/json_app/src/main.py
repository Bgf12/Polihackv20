import asyncio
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

# ---------- base sizes (at scale 1.0) ----------
# The app multiplies all of these by a factor that follows the screen size.
PANEL_WIDTH = 140      # floor list on the left
STRIP_HEIGHT = 46      # floor list along the top (narrow screens)
STATUS_HEIGHT = 52     # top bar
PLAN_PADDING = 12      # empty space around the plan
DETAILS_WIDTH = 280    # room details panel
EXTRA_MARGIN = 0       # raise this (for example 20) if the plan is cut off at the edges
COMPACT_BELOW = 700    # screens narrower than this (in px) use the compact layout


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


def people_source_name(source):
    """Turn the gateway's 'people_source' text into plain words."""
    if source.startswith("people_count"):
        return "camera"
    if source == "ble_count":
        return "BLE devices"
    return "no data"


def read_viewbox(svg_text):
    """Find the viewBox of an SVG: [min_x, min_y, width, height]."""
    match = re.search(r'viewBox\s*=\s*["\']([^"\']+)["\']', svg_text)
    if match:
        try:
            numbers = [float(n) for n in re.split(r"[ ,]+", match.group(1).strip())]
            if len(numbers) == 4 and numbers[2] > 0 and numbers[3] > 0:
                return numbers
        except ValueError:
            pass
    return list(DEFAULT_VIEWBOX)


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


def main(page: ft.Page):
    page.padding = 0
    page.bgcolor = BG

    # k  = scale for the app's own parts (bars, buttons, text)
    # lk = scale for the room labels (follows the size of the plan)
    ui = {"k": 1.0, "lk": 1.0, "compact": False}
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

    def px(value):
        return value * ui["k"]

    def lpx(value):
        return value * ui["lk"]

    selected = {"floor": None}    # the number of the floor that is open
    latest = {"data": None}       # the last status we received
    plans = {}                    # floor number -> {"version", "bytes", "viewbox"}
    floor_sig = {"value": None}   # tells us when the floor list must be redrawn
    details = {"room_id": None, "tick": 0, "result": None}   # the open details panel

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
    map_holder = ft.Container(expand=True, bgcolor="#eef1f5")
    layer = ft.Stack(expand=True)

    plan_box = ft.Container(
        content=ft.Stack(expand=True, controls=[map_holder, layer]),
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
    details_info = ft.Column(spacing=6)
    details_box = ft.Container(
        content=ft.Column(
            [
                ft.Row([details_title, details_close]),
                details_camera,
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
        vertical_alignment=ft.CrossAxisAlignment.CENTER,
    )
    floor_strip = ft.Container(
        content=floor_row,
        height=STRIP_HEIGHT,
        padding=6,
        bgcolor=PANEL,
        visible=False,
    )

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

    # ---------- sizes that follow the screen ----------
    def update_scale():
        width = size["w"]
        height = size["h"]
        ui["compact"] = width < COMPACT_BELOW
        ui["k"] = min(max(min(width / 900, height / 600), 0.75), 1.5)

    def apply_layout():
        """Set every fixed size from the current scale, and pick the layout."""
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

        details_title.size = px(16)
        details_close_text.size = px(16)
        details_close.padding = px(6)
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

        # the labels get smaller when the plan is small, and bigger when it is big
        ui["lk"] = min(max(box_w / 800, 0.55), 1.5)

    def set_map():
        resize_plan()
        plan = plans.get(selected["floor"])
        if plan is None:
            map_holder.content = None   # not downloaded yet
            return

        map_holder.content = ft.Image(
            src=plan["bytes"],
            fit=ft.BoxFit.FILL,
            expand=True,
            error_content=ft.Text("The floor plan could not be drawn", color=BG),
        )

    def make_label(room):
        state = room["state"]
        color = STATE_COLORS.get(state, GREY)

        if state == "UNKNOWN":
            seconds = room["last_seen_ago_ms"] // 1000
            main_text = "no data"
            main_size = 14
            small_text = f"last seen {seconds}s ago"
            small_color = MUTED
        elif state == "BLOCKED":
            main_text = str(room["people_count"])
            main_size = 22
            small_text = room["hazard"]
            small_color = color
        else:
            main_text = str(room["people_count"])
            main_size = 22
            small_text = ""
            small_color = MUTED

        lines = [
            ft.Container(width=lpx(36), height=lpx(4), bgcolor=color, border_radius=lpx(2)),
            ft.Text(room["room_name"], size=lpx(11), color=MUTED),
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

    def show_rooms():
        data = latest["data"]
        floor_number = selected["floor"]
        if data is None or floor_number is None:
            return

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
        for room in data["rooms"]:
            if room["floor"] != floor_number:
                continue  # this room is on another floor
            if not room.get("has_coords"):
                continue  # no position on the plan yet

            # position in the SVG -> position in pixels inside the plan box
            center_x = (room["x"] - min_x) / width * box_w
            center_y = (room["y"] - min_y) / height * box_h
            layer.controls.append(
                ft.Container(
                    content=make_label(room),
                    left=center_x - slot_w / 2,
                    top=center_y - slot_h / 2,
                    width=slot_w,
                    height=slot_h,
                    alignment=ft.Alignment.CENTER,
                )
            )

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
    def open_details(room_id):
        details["room_id"] = room_id
        details["tick"] = 0
        details["result"] = None
        details_title.value = "Loading..."
        details_info.controls.clear()
        details_camera.content = None
        details_overlay.visible = True
        page.update()
        page.run_task(update_details)   # fetch the details right away

    def close_details():
        details["room_id"] = None
        details["result"] = None
        details_camera.content = None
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
            if details["tick"] % 3 == 0:   # a new picture every 3 seconds
                separator = "&" if "?" in url else "?"
                details_camera.content = ft.Image(
                    src=f"{url}{separator}t={int(time.time() * 1000)}",
                    fit=ft.BoxFit.CONTAIN,
                    error_content=ft.Text("No camera picture", size=px(12), color=MUTED),
                )
            details["tick"] += 1
        else:
            details_camera.content = ft.Text(
                "No camera for this room", size=px(12), color=MUTED
            )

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
                    plans[floor_number] = {
                        "version": info["map_version"],
                        "bytes": svg_bytes,
                        "viewbox": read_viewbox(svg_bytes.decode("utf-8", errors="ignore")),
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
            ft.Stack(expand=True, controls=[plan_area, details_overlay]),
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
                        controls=[floor_panel, right_column],   # panel only on wide screens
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