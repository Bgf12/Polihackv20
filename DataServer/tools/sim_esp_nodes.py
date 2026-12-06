#!/usr/bin/env python3
"""
Simulate ESP-WIFI-MESH room nodes pushing telemetry to the STM32H7 gateway.

  python3 tools/sim_esp_nodes.py 192.168.1.37               # UDP :5005, 4 nodes, schema v1
  python3 tools/sim_esp_nodes.py 192.168.1.37 --http        # POST /api/room instead
  python3 tools/sim_esp_nodes.py 192.168.1.37 --fire node-a1b2c3   # that node adds "hazard":"FIRE"
  python3 tools/sim_esp_nodes.py 192.168.1.37 --hazard node-a1b2c3=PANIC   # any hazard type, repeatable
  python3 tools/sim_esp_nodes.py 192.168.1.37 --legacy      # old room_id/people_count format
  python3 tools/sim_esp_nodes.py 192.168.1.37 --floors      # nodes also announce "floor" (0, 0, 1, -1)

Schema v1 (ESP32-S3 nodes):
  {"v":1,"id":"node-a1b2c3","ble_count":3,"sensors":{"temp_c":21.4}}
  python3 tools/sim_esp_nodes.py --discover                 # find the gateway (UDP 5006)

Standard library only.
"""
import argparse
import json
import random
import socket
import time
import urllib.request

ROOMS = [(101, "Lab A"), (102, "Corridor B"), (103, "Office 3"), (104, "Server Room")]
NODES = ["node-a1b2c3", "node-a1b2c4", "node-0f3e21", "node-7700aa"]
# initial floor each node announces with --floors (used by the gateway only
# until the app assigns a floor)
NODE_FLOORS = {"node-a1b2c3": 0, "node-a1b2c4": 0, "node-0f3e21": 1, "node-7700aa": -1}


def discover(timeout=3.0):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    s.settimeout(timeout)
    s.sendto(b"DISCOVER", ("255.255.255.255", 5006))
    try:
        data, addr = s.recvfrom(2048)
        print(f"gateway at {addr[0]}: {data.decode()}")
        return addr[0]
    except socket.timeout:
        print("no gateway answered (is it on this subnet?)")
        return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("gateway", nargs="?")
    ap.add_argument("--http", action="store_true", help="use HTTP POST /api/room")
    ap.add_argument("--fire", help="room_id (legacy) or node id that reports FIRE")
    ap.add_argument("--hazard", action="append", default=[], metavar="NODE=TYPE",
                    help="node reports this hazard, e.g. node-a1b2c3=PANIC (repeatable)")
    ap.add_argument("--legacy", action="store_true", help="send the old room_id/people_count format")
    ap.add_argument("--floors", action="store_true", help='add an initial "floor" to schema v1 messages')
    ap.add_argument("--period", type=float, default=2.0)
    ap.add_argument("--discover", action="store_true")
    a = ap.parse_args()

    gw = a.gateway or (discover() if a.discover or not a.gateway else None)
    if a.discover and not a.gateway:
        return
    if not gw:
        return

    hazards = dict(h.split("=", 1) for h in a.hazard if "=" in h)
    if a.fire:
        hazards.setdefault(a.fire, "FIRE")

    udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    udp.settimeout(1.0)
    while True:
        senders = ROOMS if a.legacy else [(n, None) for n in NODES]
        for rid, name in senders:
            if a.legacy:
                msg = {
                    "room_id": rid,
                    "room_name": name,
                    "people_count": random.randint(0, 6),
                    "hazard": hazards.get(str(rid), "NONE"),
                    "online": True,
                }
            else:
                msg = {
                    "v": 1,
                    "id": rid,
                    "ble_count": random.randint(0, 6),
                    "sensors": {"temp_c": round(random.uniform(19.0, 24.0), 1)},
                }
                if a.floors:
                    msg["floor"] = NODE_FLOORS[rid]
                if rid in hazards:
                    msg["hazard"] = hazards[rid]
            body = json.dumps(msg).encode()
            if a.http:
                req = urllib.request.Request(f"http://{gw}/api/room", data=body,
                                             headers={"Content-Type": "application/json"})
                with urllib.request.urlopen(req, timeout=2) as r:
                    print(rid, r.status, r.read().decode())
            else:
                udp.sendto(body, (gw, 5005))
                try:
                    print(rid, udp.recvfrom(256)[0].decode())
                except socket.timeout:
                    print(rid, "(no ack)")
        time.sleep(a.period)


if __name__ == "__main__":
    main()
