#!/usr/bin/env bash
# Chaos simulation for the STM32H7 room gateway.
#
# Speaks the gateway's own APIs:
#   - ESP telemetry schema v1 over UDP :5005 (exactly what the ESP32-S3 nodes send):
#       {"v":1,"id":"node-XXXXXX","people_count":N,"ble_count":N,
#        "sensors":{"temp_c":T,"hum_pct":H},"floor":F,"hazard":"...","room_name":"...","online":true}
#     plus mesh-root style batches ([{...},{...}]) over UDP and POST /api/room
#   - POST   /api/room/location     place the 10 nodes on floors 0-2
#   - GET    /api/status            building / floor / room state
#   - GET    /api/log?since=N       the gateway's event log (what it decided happened)
#   - GET    /api/floors            floors that existed before the run (kept at cleanup)
#   - DELETE /api/rooms/<id>        cleanup: every node this run created
#   - DELETE /api/floors/<N>        cleanup: floors this run created
#
# Phases: calm -> panic -> fire + smoke -> total chaos -> crowd migration with
# random blackouts and new hazard types -> hazard flapping -> mesh batches and
# ghost nodes -> malformed packets -> HTTP stampede during a UDP burst ->
# all clear -> cleanup (also on Ctrl-C or error).
#
# Usage: tools/chaos_simulation.sh [gateway_ip] [udp_port] [http_port]
# Needs bash, curl; jq for the status / event-log printouts and floor cleanup.
set -euo pipefail

GATEWAY_IP="${1:-192.168.0.102}"
UDP_PORT="${2:-5005}"
HTTP_PORT="${3:-80}"
BASE_URL="http://${GATEWAY_IP}:${HTTP_PORT}"
HAVE_JQ=0
command -v jq >/dev/null 2>&1 && HAVE_JQ=1

# ---------------------------------------------------------------------------
# Terminal alerts
# ---------------------------------------------------------------------------
alert() {
  local level="$1" title="$2" body="$3"
  case "$level" in
    critical) echo "🚨 [CRITICAL] ${title} — ${body}" ;;
    warn)     echo "⚠️  [WARN] ${title} — ${body}" ;;
    *)        echo "ℹ️  [INFO] ${title} — ${body}" ;;
  esac
}

# ---------------------------------------------------------------------------
# 10-Node Building Topology: "id|floor|room_name|x|y|base_people|base_ble|base_temp|base_hum"
# ---------------------------------------------------------------------------
NODES=(
  "node-0f0001|0|Main Lobby|150.0|420.0|6|9|22.1|45.0"
  "node-0f0002|0|Cafeteria|380.0|420.0|12|18|23.4|52.0"
  "node-0f0003|0|Security Desk|150.0|210.0|2|3|21.8|44.0"
  "node-0f0004|0|Ground Stairwell|580.0|310.0|1|2|21.5|43.0"
  "node-0f0101|1|Lab A|200.0|180.0|4|9|21.4|41.0"
  "node-0f0102|1|Open Office 1|440.0|180.0|14|20|22.7|46.0"
  "node-0f0103|1|Conference Room|440.0|390.0|8|11|22.9|48.0"
  "node-0f0201|2|Server Room|190.0|200.0|1|2|19.2|35.0"
  "node-0f0202|2|Exec Suite|460.0|200.0|3|5|22.3|44.0"
  "node-0f0203|2|Top Stairwell|580.0|320.0|0|0|21.0|42.0"
)
# Nodes that appear out of nowhere in phase 7 (not in the topology above)
GHOSTS=("node-0fdead" "node-0fbeef" "node-0fcafe")
# Every hazard type the run uses; the gateway accepts any name
HAZARDS=("NONE" "NONE" "NONE" "SMOKE" "PANIC" "FIRE" "HAZMAT" "GAS_LEAK" "FLOOD" "INTRUDER" "EARTHQUAKE" "SOS")

# One datagram per report, fire-and-forget like the ESP nodes (the gateway's
# {"ok":..} reply is not awaited). bash's /dev/udp avoids nc's 1 s wait.
send_udp() {
  local payload="$1"
  if ! { printf '%s' "$payload" > "/dev/udp/${GATEWAY_IP}/${UDP_PORT}"; } 2>/dev/null; then
    printf '%s' "$payload" | nc -u -w1 "$GATEWAY_IP" "$UDP_PORT" >/dev/null || true
  fi
}

# report id floor name people ble temp hum hazard [online]
report() {
  printf '{"v":1,"id":"%s","people_count":%s,"ble_count":%s,"sensors":{"temp_c":%s,"hum_pct":%s},"floor":%s,"hazard":"%s","room_name":"%s","online":%s}' \
    "$1" "$4" "$5" "$6" "$7" "$2" "$8" "$3" "${9:-true}"
}

rand_temp() { echo "$((19 + RANDOM % ${1:-60})).$((RANDOM % 10))"; }
rand_hum()  { echo "$((10 + RANDOM % 85)).$((RANDOM % 10))"; }

# ---------------------------------------------------------------------------
# Event log + status
# ---------------------------------------------------------------------------
LOG_SEQ=0
show_new_events() {
  [[ "$HAVE_JQ" == 1 ]] || return 0
  local log last
  log=$(curl -s --max-time 3 "${BASE_URL}/api/log?since=${LOG_SEQ}&limit=100" || echo "")
  [[ -z "$log" ]] && return 0
  last=$(echo "$log" | jq -r '.last_seq // 0' 2>/dev/null || echo "$LOG_SEQ")
  if [[ "$last" -lt "$LOG_SEQ" ]]; then LOG_SEQ=0; fi   # gateway restarted
  echo "← [GET /api/log?since=${LOG_SEQ}] gateway events:"
  echo "$log" | jq -r '.events[] | "   #\(.seq) [\(.severity | ascii_upcase)] \(.text)"' 2>/dev/null || true
  LOG_SEQ="$last"
}

check_status() {
  local response
  response=$(curl -s --max-time 3 "${BASE_URL}/api/status" || echo "")
  if [[ -z "$response" ]]; then
    alert critical "Gateway unreachable" "No HTTP response from ${BASE_URL}"
    return
  fi
  if [[ "$HAVE_JQ" == 1 ]]; then
    local b_status total_people max_temp stale_count alert_rooms
    b_status=$(echo "$response" | jq -r '.building_status // "UNKNOWN"')
    total_people=$(echo "$response" | jq -r '.total_people // 0')
    max_temp=$(echo "$response" | jq -r '.max_temp_c // 0')
    stale_count=$(echo "$response" | jq '[.rooms[]? | select(.stale == true)] | length')
    alert_rooms=$(echo "$response" | jq -r '[.rooms[]? | select(.hazard != "NONE" and .hazard != null) | "\(.room_name) (F\(.floor): \(.hazard))"] | join(", ")')

    if [[ "$b_status" == CRITICAL* ]]; then
      alert critical "${b_status}" "People: ${total_people} | Max temp: ${max_temp}°C | Active: ${alert_rooms:-check map}"
    elif [[ "$b_status" == "DEGRADED" ]]; then
      alert warn "DEGRADED: rooms silent" "People: ${total_people} | Max temp: ${max_temp}°C"
    else
      alert info "${b_status}" "People: ${total_people} | Max temp: ${max_temp}°C"
    fi
    if [[ "$stale_count" -gt 0 ]]; then
      alert critical "Nodes offline (${stale_count})" \
        "$(echo "$response" | jq -r '[.rooms[]? | select(.stale == true) | .room_name] | join(", ")')"
    fi
    echo "← [GET /api/status]:"
    echo "$response" | jq '{
      building_status,
      total_people,
      max_temp_c,
      floors: [.floors[]? | {floor, floor_name, floor_people, floor_status}],
      flagged_rooms: [.rooms[]? | select(.hazard != "NONE" or .stale == true) | {id, floor, room_name, people_count, ble_devices, temp_c, hum_pct, hazard, stale}]
    }'
  else
    echo "← [GET /api/status]: $response"
  fi
  show_new_events
  echo "=================================================================="
}

# ---------------------------------------------------------------------------
# Cleanup: delete every node this run created, and floors that did not exist
# before. Runs at the end, and also on Ctrl-C or an error.
# ---------------------------------------------------------------------------
FLOORS_BEFORE=""
CLEANED=0
cleanup() {
  [[ "$CLEANED" == 1 ]] && return
  CLEANED=1
  echo
  echo "[Cleanup] Removing the simulation nodes from the gateway..."
  local removed=0 id code
  for entry in "${NODES[@]}"; do
    id="${entry%%|*}"
    code=$(curl -s -o /dev/null -w '%{http_code}' --max-time 3 -X DELETE "${BASE_URL}/api/rooms/${id}" || echo 000)
    [[ "$code" == 200 ]] && removed=$((removed + 1))
  done
  for id in "${GHOSTS[@]}"; do
    code=$(curl -s -o /dev/null -w '%{http_code}' --max-time 3 -X DELETE "${BASE_URL}/api/rooms/${id}" || echo 000)
    [[ "$code" == 200 ]] && removed=$((removed + 1))
  done
  echo "  → ${removed} node(s) deleted"
  if [[ "$HAVE_JQ" == 1 && -n "$FLOORS_BEFORE" ]]; then
    local f
    for f in $(curl -s --max-time 3 "${BASE_URL}/api/floors" | jq -r '.floors[]?.floor' 2>/dev/null || true); do
      if ! grep -qx -- "$f" <<< "$FLOORS_BEFORE"; then
        code=$(curl -s -o /dev/null -w '%{http_code}' --max-time 3 -X DELETE "${BASE_URL}/api/floors/${f}" || echo 000)
        [[ "$code" == 200 ]] && echo "  → floor ${f} (created by this run) deleted" \
                             || echo "  → floor ${f} kept (HTTP ${code}: still has nodes?)"
      fi
    done
  fi
  show_new_events
}
trap cleanup EXIT
trap 'echo; echo "Interrupted."; exit 130' INT TERM

echo "=== MULTI-SENSOR CHAOS SIMULATION (${GATEWAY_IP}) ==="
if [[ "$HAVE_JQ" == 1 ]]; then
  LOG_SEQ=$(curl -s --max-time 3 "${BASE_URL}/api/log?since=0&limit=1" | jq -r '.last_seq // 0' 2>/dev/null || echo 0)
  FLOORS_BEFORE=$(curl -s --max-time 3 "${BASE_URL}/api/floors" | jq -r '.floors[]?.floor' 2>/dev/null || true)
fi

# ---------------------------------------------------------------------------
# 0. Place all 10 nodes on the floor maps
# ---------------------------------------------------------------------------
echo "→ Registering 10 node coordinates across Floors 0, 1, and 2..."
for entry in "${NODES[@]}"; do
  IFS='|' read -r id floor name x y _ _ _ _ <<< "$entry"
  curl -s -o /dev/null --max-time 3 -X POST "${BASE_URL}/api/room/location" \
    -H "Content-Type: application/json" \
    -d "{\"id\":\"${id}\",\"floor\":${floor},\"room_name\":\"${name}\",\"x\":${x},\"y\":${y}}" || true
done

send_baseline_except() {
  local skip_pattern="${1:-NONE}"
  for entry in "${NODES[@]}"; do
    IFS='|' read -r id floor name x y people ble temp hum <<< "$entry"
    if [[ "$skip_pattern" != "NONE" && "$id" =~ $skip_pattern ]]; then
      continue
    fi
    send_udp "$(report "$id" "$floor" "$name" "$people" "$ble" "$temp" "$hum" NONE)"
  done
}

# ---------------------------------------------------------------------------
# 1. Calm baseline (51 people across 3 floors)
# ---------------------------------------------------------------------------
echo "[Phase 1] Calm baseline — 51 occupants across 10 rooms..."
send_baseline_except "NONE"
sleep 1
check_status
sleep 2

# ---------------------------------------------------------------------------
# 2. Panic button in the Exec Suite (Floor 2)
# ---------------------------------------------------------------------------
echo "[Phase 2] PANIC BUTTON in Exec Suite (Floor 2)..."
send_baseline_except "node-0f0202"
send_udp "$(report node-0f0202 2 "Exec Suite" 3 5 22.6 45.0 PANIC)"
sleep 1
check_status
sleep 2

# ---------------------------------------------------------------------------
# 3. Server Room fire + smoke in the top stairwell
# ---------------------------------------------------------------------------
echo "[Phase 3] Server Room FIRE (68.5 °C, 14.2 % RH) + Top Stairwell SMOKE..."
send_baseline_except "node-0f0202|node-0f0201|node-0f0203"
send_udp "$(report node-0f0202 2 "Exec Suite" 3 5 23.1 44.0 PANIC)"
send_udp "$(report node-0f0201 2 "Server Room" 1 0 68.5 14.2 FIRE)"
send_udp "$(report node-0f0203 2 "Top Stairwell" 4 6 36.0 28.5 SMOKE)"
sleep 1
check_status
sleep 2

# ---------------------------------------------------------------------------
# 4. Total building chaos: 4 hazards, stairwell bottleneck, burned-out node
# ---------------------------------------------------------------------------
echo "[Phase 4] FULL MULTI-FLOOR CHAOS — 4 simultaneous hazards, 26-person stairwell bottleneck, 1 destroyed node!"
send_udp "$(report node-0f0201 2 "Server Room" 1 0 89.0 9.5 FIRE false)"
send_udp "$(report node-0f0202 2 "Exec Suite" 2 3 34.2 31.0 SMOKE)"
send_udp "$(report node-0f0203 2 "Top Stairwell" 0 0 49.8 22.0 SMOKE)"
send_udp "$(report node-0f0101 1 "Lab A" 2 0 58.4 92.0 HAZMAT)"
send_udp "$(report node-0f0102 1 "Open Office 1" 3 4 31.5 55.0 SMOKE)"
send_udp "$(report node-0f0103 1 "Conference Room" 0 0 24.0 49.0 NONE)"
send_udp "$(report node-0f0001 0 "Main Lobby" 9 14 23.5 47.0 PANIC)"
send_udp "$(report node-0f0002 0 "Cafeteria" 2 3 51.2 68.0 SMOKE)"
send_udp "$(report node-0f0003 0 "Security Desk" 2 3 22.4 45.0 NONE)"
send_udp "$(report node-0f0004 0 "Ground Stairwell" 26 38 27.8 61.0 NONE)"
sleep 1
check_status
sleep 2

# ---------------------------------------------------------------------------
# 5. Crowd migration: 10 waves, random hazards (incl. new types), random
#    blackouts (online:false) and nodes that simply stop reporting for a wave
# ---------------------------------------------------------------------------
echo "[Phase 5] Crowd migration — 10 waves with random hazards, blackouts and silent nodes..."
for wave in $(seq 1 10); do
  for entry in "${NODES[@]}"; do
    IFS='|' read -r id floor name _ _ _ _ _ _ <<< "$entry"
    [[ "$id" == "node-0f0201" ]] && continue                  # the Server Room stays dead
    r=$((RANDOM % 10))
    if [[ $r -eq 0 ]]; then continue; fi                         # 10 %: silent this wave
    online=true
    [[ $r -eq 1 ]] && online=false                               # 10 %: reports offline
    people=$((RANDOM % 25))
    send_udp "$(report "$id" "$floor" "$name" "$people" "$((people + RANDOM % 8))" \
                "$(rand_temp 70)" "$(rand_hum)" "${HAZARDS[$((RANDOM % ${#HAZARDS[@]}))]}" "$online")"
  done
  echo "  → wave ${wave}/10 sent"
  sleep 0.5
done
check_status

# ---------------------------------------------------------------------------
# 6. Hazard flapping: a faulty detector toggles FIRE / NONE 20 times
# ---------------------------------------------------------------------------
echo "[Phase 6] Flapping detector — Conference Room toggles FIRE/NONE 20× in 2 s..."
for i in $(seq 1 20); do
  h=NONE; (( i % 2 )) && h=FIRE
  send_udp "$(report node-0f0103 1 "Conference Room" 5 7 "$(rand_temp 40)" 48.0 "$h")"
  sleep 0.1
done
check_status

# ---------------------------------------------------------------------------
# 7. Mesh-root batches + ghost nodes that are not on any map
# ---------------------------------------------------------------------------
echo "[Phase 7] Mesh batches (UDP array + HTTP POST /api/room) + ghost nodes appearing..."
send_udp "[$(report node-0f0001 0 "Main Lobby" 15 22 24.0 50.0 PANIC),$(report node-0f0002 0 "Cafeteria" 0 1 63.0 30.0 FIRE),$(report "${GHOSTS[0]}" 1 "Ghost A" 2 3 29.0 40.0 GAS_LEAK)]"
curl -s -o /dev/null --max-time 3 -X POST "${BASE_URL}/api/room" -H "Content-Type: application/json" \
  -d "{\"rooms\":[$(report "${GHOSTS[1]}" 2 "Ghost B" 1 1 22.0 50.0 SOS),$(report "${GHOSTS[2]}" 0 "Ghost C" 7 9 21.0 95.0 FLOOD),$(report node-0f0004 0 "Ground Stairwell" 31 40 30.0 65.0 SMOKE)]}" || true
sleep 1
check_status

# ---------------------------------------------------------------------------
# 8. Malformed packets: the gateway must reject or ignore them and keep going
# ---------------------------------------------------------------------------
echo "[Phase 8] Garbage on the wire — malformed / hostile packets..."
GARBAGE=(
  'not json at all'
  '{"v":1,"people_count":3}'
  '{"v":1,"id":"bad id with spaces","people_count":1}'
  '{"v":1,"id":"node-0f0102","people_count":"lots","ble_count":-5}'
  '{"v":1,"id":"node-0f0102","sensors":{"temp_c":9999,"hum_pct":-40}}'
  '{"v":1,"id":"node-0f0102",'
  '[]'
  '{"v":1,"id":"this-node-id-is-far-too-long-for-the-gateway","hazard":"FIRE"}'
  '{"v":1,"id":"node-0f0102","hazard":"THIS_HAZARD_NAME_IS_MUCH_TOO_LONG"}'
  "{\"v\":1,\"id\":\"node-0f0102\",\"room_name\":\"$(printf 'X%.0s' $(seq 1 300))\"}"
)
for g in "${GARBAGE[@]}"; do send_udp "$g"; done
code=$(curl -s -o /dev/null -w '%{http_code}' --max-time 3 -X POST "${BASE_URL}/api/room" \
  -H "Content-Type: application/json" -d '{"rooms":[{"v":1}]}' || echo 000)
echo "  → ${#GARBAGE[@]} malformed UDP packets sent; malformed HTTP batch answered ${code} (expect 400)"
sleep 1
check_status

# ---------------------------------------------------------------------------
# 9. HTTP stampede: 3 clients hammer /api/status during a UDP burst
# ---------------------------------------------------------------------------
echo "[Phase 9] HTTP stampede — 3 parallel clients × 30 GET /api/status during a 100-packet UDP burst..."
STAMPEDE_DIR=$(mktemp -d)
for c in 1 2 3; do
  ( for _ in $(seq 1 30); do
      curl -s -o /dev/null -w '%{http_code}\n' --max-time 3 "${BASE_URL}/api/status" || echo 000
    done > "${STAMPEDE_DIR}/client${c}" ) &
done
for _ in $(seq 1 10); do
  for entry in "${NODES[@]}"; do
    IFS='|' read -r id floor name _ _ _ _ _ _ <<< "$entry"
    people=$((RANDOM % 30))
    send_udp "$(report "$id" "$floor" "$name" "$people" "$((people + RANDOM % 5))" \
                "$(rand_temp 70)" "$(rand_hum)" "${HAZARDS[$((RANDOM % ${#HAZARDS[@]}))]}")"
  done
done
wait
total=$(cat "${STAMPEDE_DIR}"/client* | wc -l)
ok=$(grep -c '^200$' "${STAMPEDE_DIR}"/client* | awk -F: '{s += $2} END {print s + 0}')
rm -rf "${STAMPEDE_DIR}"
if [[ "$ok" -eq "$total" ]]; then
  alert info "Stampede survived" "${ok}/${total} status requests answered 200"
else
  alert warn "Stampede" "${ok}/${total} status requests answered 200 ($((total - ok)) failed or reset)"
fi
check_status

# ---------------------------------------------------------------------------
# 10. All clear
# ---------------------------------------------------------------------------
echo "[Phase 10] Emergency contained — every node reports NORMAL, building evacuated..."
for entry in "${NODES[@]}"; do
  IFS='|' read -r id floor name _ _ _ _ _ hum <<< "$entry"
  send_udp "$(report "$id" "$floor" "$name" 0 0 22.0 "$hum" NONE)"
done
for id in "${GHOSTS[@]}"; do
  send_udp "$(report "$id" 0 "Ghost" 0 0 22.0 45.0 NONE)"
done
sleep 1
check_status

echo "=== Chaos simulation complete ==="
# cleanup() runs on exit: deletes the simulation nodes and the floors this run created
