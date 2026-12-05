#!/usr/bin/env python3
"""
Simulate ESP-WIFI-MESH room nodes pushing telemetry to the STM32H7 gateway.

  python3 tools/sim_esp_nodes.py 192.168.1.37               # UDP :5005, 4 rooms
  python3 tools/sim_esp_nodes.py 192.168.1.37 --http        # POST /api/room instead
  python3 tools/sim_esp_nodes.py 192.168.1.37 --fire 102    # room 102 reports FIRE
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
    ap.add_argument("--fire", type=int, help="room_id that reports FIRE")
    ap.add_argument("--period", type=float, default=2.0)
    ap.add_argument("--discover", action="store_true")
    a = ap.parse_args()

    gw = a.gateway or (discover() if a.discover or not a.gateway else None)
    if a.discover and not a.gateway:
        return
    if not gw:
        return

    udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    udp.settimeout(1.0)
    while True:
        for rid, name in ROOMS:
            msg = {
                "room_id": rid,
                "room_name": name,
                "people_count": random.randint(0, 6),
                "hazard": "FIRE" if rid == a.fire else "NONE",
                "online": True,
            }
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
