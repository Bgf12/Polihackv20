import asyncio
import re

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
PANEL_WIDTH = 140   # width of the floor list on the left
EXTRA_MARGIN = 0    # raise this (for example 20) if the plan is cut off at the edges
STATUS_HEIGHT = 52  # height of the top bar
PLAN_PADDING = 12   # empty space around the plan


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


def make_chip(label, value, color=TEXT):
    """A small rounded box like  'People 12'."""
    return ft.Container(
        content=ft.Row(
            [
                ft.Text(label, size=11, color=MUTED),
                ft.Text(str(value), size=13, weight=ft.FontWeight.BOLD, color=color),
            ],
            spacing=6,
            tight=True,
        ),
        bgcolor=CARD,
        padding=8,
        border_radius=16,
    )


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


def main(page: ft.Page):
    page.padding = 0
    page.bgcolor = BG

    map_holder = ft.Container(expand=True, bgcolor="#eef1f5")
    layer = ft.Stack(expand=True)

    # the top bar: a colored pill with the building status, then small info chips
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

    # the plan and its labels live together in one box with the plan's own shape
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

    selected = {"floor": None}    # the number of the floor that is open
    latest = {"data": None}       # the last status we received
    plans = {}                    # floor number -> {"version", "bytes", "viewbox"}
    floor_sig = {"value": None}   # tells us when the floor list must be redrawn

    # ---------- the floor list on the left ----------
    floor_column = ft.Column(spacing=6)

    def refresh_floor_buttons():
        floor_column.controls.clear()
        data = latest["data"]
        if data is None:
            return

        for info in data["floors"]:
            number = info["floor"]
            is_selected = number == selected["floor"]
            has_alert = info["active_alerts"] > 0

            # a small dot that turns red when this floor has a hazard
            dot = ft.Container(
                width=10, height=10, border_radius=5, bgcolor=RED if has_alert else OFF
            )

            floor_column.controls.append(
                ft.Container(
                    content=ft.Row(
                        [
                            dot,
                            ft.Text(
                                info["floor_name"],
                                size=13,
                                color=TEXT,
                                weight=ft.FontWeight.BOLD if is_selected else ft.FontWeight.NORMAL,
                                expand=True,
                                max_lines=2,
                                overflow=ft.TextOverflow.ELLIPSIS,
                            ),
                        ],
                        spacing=8,
                    ),
                    bgcolor=ACCENT if is_selected else CARD,
                    padding=10,
                    border_radius=10,
                    on_click=lambda e, n=number: select_floor(n),
                )
            )

    floor_panel = ft.Container(
        content=ft.Column(
            [
                ft.Text("FLOORS", size=11, weight=ft.FontWeight.BOLD, color=MUTED),
                floor_column,
            ],
            spacing=10,
        ),
        width=PANEL_WIDTH,
        padding=8,
        bgcolor=PANEL,
    )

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

        free_w = max(
            (page.width or 800) - PANEL_WIDTH - inset_x - EXTRA_MARGIN - 2 * PLAN_PADDING, 1
        )
        free_h = max(
            (page.height or 600) - inset_y - EXTRA_MARGIN - STATUS_HEIGHT - 2 * PLAN_PADDING, 1
        )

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
            ft.Container(width=36, height=4, bgcolor=color, border_radius=2),
            ft.Text(room["room_name"], size=11, color=MUTED),
            ft.Text(main_text, size=main_size, weight=ft.FontWeight.BOLD, color=TEXT),
        ]
        if small_text:
            lines.append(
                ft.Text(small_text, size=11, weight=ft.FontWeight.BOLD, color=small_color)
            )
        if room.get("has_temp") and room.get("temp_c") is not None:
            lines.append(
                ft.Text(
                    f"{room['temp_c']:.1f} °C",
                    size=11,
                    color=RED if state == "BLOCKED" else MUTED,
                )
            )

        return ft.Container(
            content=ft.Column(
                lines,
                spacing=2,
                tight=True,
                horizontal_alignment=ft.CrossAxisAlignment.CENTER,
            ),
            bgcolor=CARD,
            padding=8,
            border_radius=10,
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

        layer.controls.clear()
        for room in data["rooms"]:
            if room["floor"] != floor_number:
                continue  # this room is on another floor
            if not room.get("has_coords"):
                continue  # no position on the plan yet

            fraction_x = (room["x"] - min_x) / width
            fraction_y = (room["y"] - min_y) / height
            layer.controls.append(
                ft.Container(
                    content=make_label(room),
                    alignment=ft.Alignment(fraction_x * 2 - 1, fraction_y * 2 - 1),
                    expand=True,
                )
            )

        # the top bar
        building = data["building_status"]
        status_pill_text.value = building.replace("_", " ")
        status_pill.bgcolor = building_color(building)

        status_chips.controls.clear()
        status_chips.controls.append(
            ft.Text(info["floor_name"], size=14, weight=ft.FontWeight.BOLD, color=TEXT)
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
        show_rooms()   # redraw at once with the data we already have
        page.update()

    # ---------- the update loop ----------
    async def poll():
        while True:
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
                        size=11,
                        color=MUTED,
                        max_lines=1,
                        overflow=ft.TextOverflow.ELLIPSIS,
                    )
                )
            page.update()
            await asyncio.sleep(1)

    # ---------- put it all on screen ----------
    set_map()

    page.add(
        ft.SafeArea(
            expand=True,
            content=ft.Row(
                expand=True,
                spacing=0,
                controls=[
                    floor_panel,
                    ft.Column(
                        expand=True,
                        spacing=0,
                        controls=[status_bar, plan_area],
                    ),
                ],
            ),
        )
    )

    def handle_resize(e):
        resize_plan()
        page.update()

    page.on_resize = handle_resize
    handle_resize(None)   # fit the plan once at the start

    page.run_task(poll)


if __name__ == "__main__":
    ft.run(main)