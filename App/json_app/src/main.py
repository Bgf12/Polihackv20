import asyncio
import re

import flet as ft
import requests

GATEWAY = "http://192.168.0.102"   # your gateway's IP

# One entry per floor.
#   number:  the first digit of the room ids on that floor
#   map:     the SVG file in the assets folder
#   viewbox: [min_x, min_y, width, height] copied from that SVG
FLOORS = [
    {"number": 1, "name": "Floor 1", "map": "gateway"},
    {"number": 2, "name": "Floor 2", "map": "floor_2.svg", "viewbox": [0, 0, 800, 600]},
    {"number": 3, "name": "Floor 3", "map": "floor_3.svg", "viewbox": [0, 0, 800, 600]},
]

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

BUILDING_COLORS = {
    "NORMAL": GREEN,
    "DEGRADED": ORANGE,
    "EMERGENCY": RED,
}

DEFAULT_VIEWBOX = [0.0,  0.0, 800.0, 600.0]
PANEL_WIDTH = 110   # width of the floor list on the left
EXTRA_MARGIN = 0    # raise this (for example 20) if the plan is cut off at the edges
STATUS_HEIGHT = 52  # height of the top bar
PLAN_PADDING = 12   # empty space around the plan


def floor_of(room):
    """Floor number = first digit of the room id (101 -> 1, 205 -> 2)."""
    return int(str(room["room_id"])[0])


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



def uses_gateway_map(floor):
    return floor["map"] == "gateway"

def read_viewbox(svg_text):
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

def download_map():
    response = requests.get(GATEWAY + "/api/map", timeout=5)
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

    selected = {"index": 0}   # which floor is open
    latest = {"data": None}   # the last status we received
    floor_alerts = {}         # floor number -> True if it has a hazard
    gateway_map = {"version" : None, "bytes" : None, "viewbox" : list(DEFAULT_VIEWBOX)}

    # ---------- the floor list on the left ----------
    floor_column = ft.Column(spacing=6)

    def refresh_floor_buttons():
        floor_column.controls.clear()
        for i, floor in enumerate(FLOORS):
            is_selected = i == selected["index"]
            has_alert = floor_alerts.get(floor["number"], False)

            if is_selected:
                color = ft.Colors.BLUE
            elif has_alert:
                color = ft.Colors.RED
            else:
                color = ft.Colors.GREY

            label = floor["name"] + ("  !" if has_alert else "")
            floor_column.controls.append(
                ft.Container(
                    content=ft.Text(
                        label,
                        color=ft.Colors.WHITE,
                        weight=ft.FontWeight.BOLD if is_selected else ft.FontWeight.NORMAL,
                    ),
                    bgcolor=color,
                    padding=10,
                    border_radius=8,
                    on_click=lambda e, index=i: select_floor(index),
                )
            )

    floor_panel = ft.Container(
        content=floor_column,
        width=PANEL_WIDTH,
        padding=8,
        bgcolor=ft.Colors.BLACK,
    )

    # ---------- map and rooms ----------
        
    def floor_viewbox(floor):
        if uses_gateway_map(floor):            
            return gateway_map["viewbox"]
        return floor["viewbox"]

    def safe_insets():
        """Space taken by the notch and system bars: (left+right, top+bottom)."""
        try:
            p = page.media.padding
            return p.left + p.right, p.top + p.bottom
        except Exception:
            return 0, 0

    def resize_plan():
        """Make plan_box the biggest box with the plan's shape that fits the screen."""
        floor = FLOORS[selected["index"]]
        _, _, plan_w, plan_h = floor_viewbox(floor)
        inset_x, inset_y = safe_insets()

        free_w = max((page.width or 800) - PANEL_WIDTH - inset_x - EXTRA_MARGIN, 1)
        free_h = max((page.height or 600) - inset_y - EXTRA_MARGIN, 1)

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
        floor = FLOORS[selected["index"]]
        resize_plan()

        if uses_gateway_map(floor):
            if gateway_map["bytes"] is None:
                map_holder.content = None   # still downloading
                return
            source = gateway_map["bytes"]
            error_text = "The map from the gateway could not be drawn"
        else:
            source = floor["map"]
            error_text = f"Could not load {floor['map']}"

        map_holder.content = ft.Image(
            src=source,
            fit=ft.BoxFit.FILL,
            expand=True,
            error_content=ft.Text(error_text, color=ft.Colors.WHITE),
        )

    def make_label(room):
        state = room["state"]

        if state == "UNKNOWN":
            seconds = room["last_seen_ago_ms"] // 1000
            main_text = "no data"
            small_text = f"last seen {seconds}s ago"
        elif state == "BLOCKED":
            main_text = str(room["people_count"])
            small_text = room["hazard"]
        else:
            main_text = str(room["people_count"])
            small_text = ""

        lines = [
            ft.Text(room["room_name"], size=12, color=ft.Colors.WHITE),
            ft.Text(main_text, size=22, weight=ft.FontWeight.BOLD, color=ft.Colors.WHITE),
        ]
        if small_text:
            lines.append(ft.Text(small_text, size=12, color=ft.Colors.WHITE))

        return ft.Container(
            content=ft.Column(
                lines,
                spacing=0,
                tight=True,
                horizontal_alignment=ft.CrossAxisAlignment.CENTER,
            ),
            bgcolor=STATE_COLORS.get(state, ft.Colors.GREY),
            padding=8,
            border_radius=8,
        )

    def show_rooms():
        data = latest["data"]
        if data is None:
            return

        # which floors have a hazard? (for the red marks in the list)
        new_alerts = {
            f["number"]: any(
                floor_of(r) == f["number"] and r["hazard"] != "NONE"
                for r in data["rooms"]
            )
            for f in FLOORS
        }
        if new_alerts != floor_alerts:
            floor_alerts.clear()
            floor_alerts.update(new_alerts)
            refresh_floor_buttons()

        floor = FLOORS[selected["index"]]
        min_x, min_y, width, height = floor_viewbox(floor)

        layer.controls.clear()
        not_placed = 0
        people = 0
        unaccounted = 0
        alerts = 0

        for room in data["rooms"]:
            if floor_of(room) != floor["number"]:
                continue  # this room belongs to another floor

            if room["stale"]:
                unaccounted += room["people_count"]
            else:
                people += room["people_count"]
            if room["hazard"] != "NONE":
                alerts += 1

            if not room.get("has_coords"):
                not_placed += 1
                continue  # no position on the map yet

            fraction_x = (room["x"] - min_x) / width
            fraction_y = (room["y"] - min_y) / height
            layer.controls.append(
                ft.Container(
                    content=make_label(room),
                    alignment=ft.Alignment(fraction_x * 2 - 1, fraction_y * 2 - 1),
                    expand=True,
                )
            )

        text = (
            f"{data['building_status']}  |  {floor['name']}: people {people},"
            f" alerts {alerts}"
        )
        if unaccounted:
            text += f", unaccounted {unaccounted}"
        if not_placed:
            text += f", not placed {not_placed}"
        status.value = text
        status_box.bgcolor = BUILDING_COLORS.get(data["building_status"], ft.Colors.GREY)

    def select_floor(index):
        selected["index"] = index
        set_map()
        refresh_floor_buttons()
        show_rooms()   # redraw at once with the data we already have
        page.update()

    # ---------- the update loop ----------
    async def poll():
        while True:
            try:
                data = await asyncio.to_thread(download_status)
                latest["data"] = data

                # download the gateway's plan only when it is needed and new
                floor = FLOORS[selected["index"]]
                if uses_gateway_map(floor) and data.get("map_version") != gateway_map["version"]:
                    svg_bytes = await asyncio.to_thread(download_map)
                    gateway_map["bytes"] = svg_bytes
                    gateway_map["viewbox"] = read_viewbox(
                        svg_bytes.decode("utf-8", errors="ignore")
                    )
                    gateway_map["version"] = data.get("map_version")
                    set_map()

                show_rooms()
            except Exception as error:
                status.value = f"No connection: {error}"
                status_box.bgcolor = ft.Colors.GREY
            page.update()
            await asyncio.sleep(1)

    # ---------- put it all on screen ----------
    set_map()
    refresh_floor_buttons()

    page.add(
        ft.SafeArea(
            expand=True,
            content=ft.Row(
                expand=True,
                spacing=0,
                controls=[
                    floor_panel,
                    ft.Stack(
                        expand=True,
                        controls=[plan_area, status_box],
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
    ft.run(main, assets_dir="assets")