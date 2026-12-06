#!/usr/bin/env bash
set -euo pipefail

GATEWAY_IP="${1:-192.168.0.102}"
UDP_PORT="${2:-5005}"
HTTP_PORT="${3:-80}"
BASE_URL="http://${GATEWAY_IP}:${HTTP_PORT}"

# ---------------------------------------------------------------------------
# Desktop Notification Helper (#notify-send with terminal fallback)
# ---------------------------------------------------------------------------
#notify() {
  #local urgency="$1"   # low | normal | critical
  #local title="$2"
  #local body="$3"
  #local icon="dialog-information"
#
  #case "$urgency" in
    #critical) icon="dialog-error" ;;
    #normal)   icon="dialog-warning" ;;
    #low)      icon="dialog-information" ;;
  #esac
#
  #echo "🔔 [NOTIFY:${urgency^^}] ${title} — ${body}"
  #if command -v #notify-send >/dev/null 2>&1; then
    ##notify-send -u "$urgency" -i "$icon" -a "Building Emergency Sim" "$title" "$body" || true
    #echo "Placholder"
  #fi
#}

# ---------------------------------------------------------------------------
# 10-Node Building Topology: "id|floor|room_name|x|y|base_people|base_ble|base_temp"
# Note: IDs use valid "node-<1..7 hex digits>" format per gateway spec.
# ---------------------------------------------------------------------------
NODES=(
  "node-0f0001|0|Main Lobby|150.0|420.0|4|6|22.1"
  "node-0f0002|0|Cafeteria|380.0|420.0|5|8|23.4"
  "node-0f0003|0|Security Desk|150.0|210.0|2|3|21.8"
  "node-0f0004|0|Ground Stairwell|580.0|310.0|1|2|21.5"
  "node-0f0101|1|Lab A|200.0|180.0|4|9|21.4"
  "node-0f0102|1|Open Office 1|440.0|180.0|6|10|22.7"
  "node-0f0103|1|Conference Room|440.0|390.0|3|5|22.9"
  "node-0f0201|2|Server Room|190.0|200.0|1|2|19.2"
  "node-0f0202|2|Exec Suite|460.0|200.0|2|4|22.3"
  "node-0f0203|2|Top Stairwell|580.0|320.0|0|0|21.0"
)

send_udp() {
  local payload="$1"
  printf '%s\n' "$payload" | nc -u -w1 "$GATEWAY_IP" "$UDP_PORT"
}

register_map_locations() {
  echo "→ Registering 10 node coordinates across Floors 0, 1, and 2..."
  for entry in "${NODES[@]}"; do
    IFS='|' read -r id floor name x y _ _ _ <<< "$entry"
    curl -s -o /dev/null -X POST "${BASE_URL}/api/room/location" \
      -H "Content-Type: application/json" \
      -d "{\"id\":\"${id}\",\"floor\":${floor},\"room_name\":\"${name}\",\"x\":${x},\"y\":${y}}" || true
  done
}

send_baseline_except() {
  local skip_pattern="${1:-NONE}"
  for entry in "${NODES[@]}"; do
    IFS='|' read -r id floor name x y people ble temp <<< "$entry"
    if [[ "$skip_pattern" != "NONE" && "$id" =~ $skip_pattern ]]; then
      continue
    fi
    send_udp "{\"v\":1,\"id\":\"${id}\",\"people_count\":${people},\"ble_count\":${ble},\"sensors\":{\"temp_c\":${temp}},\"floor\":${floor},\"hazard\":\"NONE\",\"room_name\":\"${name}\",\"online\":true}"
  done
}

check_status() {
  local response
  response=$(curl -s "${BASE_URL}/api/status" || echo "")

  if [[ -z "$response" ]]; then
    #notify "critical" "Gateway Unreachable" "No HTTP response from STM32H7 at ${BASE_URL}"
    return
  fi

  if command -v jq >/dev/null 2>&1; then
    local b_status total_people max_temp stale_count alert_rooms
    b_status=$(echo "$response" | jq -r '.building_status // "UNKNOWN"')
    total_people=$(echo "$response" | jq -r '.total_people // 0')
    max_temp=$(echo "$response" | jq -r '.max_temp_c // 0')
    stale_count=$(echo "$response" | jq '[.rooms[]? | select(.stale == true)] | length')
    alert_rooms=$(echo "$response" | jq -r '[.rooms[]? | select(.hazard != "NONE" and .hazard != null) | "\(.room_name) (F\(.floor): \(.hazard))"] | join(", ")')

    #if [[ "$b_status" == CRITICAL* ]]; then
      ##notify "critical" "🚨 SERVER ALERT: ${b_status}" "People: ${total_people} | Max Temp: ${max_temp}°C | Rooms: ${alert_rooms:-Check map}"
    #elif [[ "$b_status" == "WARNING" ]]; then
      ##notify "normal" "⚠️ SERVER WARNING: ${b_status}" "People: ${total_people} | Max Temp: ${max_temp}°C | Rooms: ${alert_rooms:-Check map}"
    #fi
#
    if [[ "$stale_count" -gt 0 ]]; then
      local stale_names
      stale_names=$(echo "$response" | jq -r '[.rooms[]? | select(.stale == true) | .room_name] | join(", ")')
      #notify "critical" "📡 NODE OFFLINE (${stale_count} Stale)" "Offline rooms: ${stale_names}"
    fi

    echo "← [GET /api/status]:"
    echo "$response" | jq '{
      building_status,
      total_people,
      max_temp_c,
      floors: [.floors[]? | {floor, floor_name, floor_people, floor_status}],
      flagged_rooms: [.rooms[]? | select(.hazard != "NONE" or .stale == true) | {id, room_id, floor, room_name, people_count, ble_count, temp_c, hazard, stale}]
    }'
  else
    echo "← [GET /api/status]: $response"
  fi
  echo "=================================================================="
}

echo "=== 10-Node Multi-Floor Emergency Simulation (${GATEWAY_IP}) ==="

# 0. Pre-place all 10 nodes onto their floor SVG maps
register_map_locations

# 1. Normal Baseline across all 10 rooms
echo "[Stage 1] Normal Occupancy (10 nodes across Floors 0, 1, 2)..."
#notify "low" "Simulation Started" "Sending NORMAL baseline across 10 nodes on Floors 0, 1, and 2."
send_baseline_except "NONE"
sleep 1
check_status
sleep 3

# 2. Smoke / VOC Detection on Floor 1 (Lab A) via MQ-3 -> hazard: "SMOKE"
echo "[Stage 2] SMOKE detected in Lab A (node-0f0101)..."
#notify "normal" "Injecting Stage 2: Smoke / VOC Alert" "Lab A (Floor 1) reporting hazard: SMOKE at 44.5°C."
send_baseline_except "node-0f0101"
send_udp '{"v":1,"id":"node-0f0101","people_count":4,"ble_count":9,"sensors":{"temp_c":44.5},"floor":1,"hazard":"SMOKE","room_name":"Lab A","online":true}'
sleep 1
check_status
sleep 3

# 3. Critical Fire + Phone-Free Trapped Occupants + Stairwell Evacuation Surge
#    - Lab A escalates to hazard: "FIRE" at 74.2°C; ble_count drops to 0, but PIR+ultrasonic
#      fused people_count stays at 2 (trapped phone-free occupants).
#    - Open Office 1 reports hazard: "GAS" from spreading fumes.
#    - Ground Stairwell surges to 15 evacuees.
echo "[Stage 3] CRITICAL_FIRE in Lab A + GAS in Open Office 1 + Stairwell Surge..."
#notify "critical" "Injecting Stage 3: Fire & Trapped Occupants" "Lab A at 74.2°C (FIRE) with 2 phone-free occupants; Ground Stairwell surging (15 people)."
send_baseline_except "node-0f0101|node-0f0102|node-0f0004"
send_udp '{"v":1,"id":"node-0f0101","people_count":2,"ble_count":0,"sensors":{"temp_c":74.2},"floor":1,"hazard":"FIRE","room_name":"Lab A","online":true}'
send_udp '{"v":1,"id":"node-0f0102","people_count":5,"ble_count":8,"sensors":{"temp_c":48.0},"floor":1,"hazard":"GAS","room_name":"Open Office 1","online":true}'
send_udp '{"v":1,"id":"node-0f0004","people_count":15,"ble_count":22,"sensors":{"temp_c":24.6},"floor":0,"hazard":"NONE","room_name":"Ground Stairwell","online":true}'
sleep 1
check_status
sleep 4

# 4. Immediate Node Offline Simulation using `"online": false` per gateway spec
echo "[Stage 4] Marking Lab A (node-0f0101) offline via \"online\": false..."
#notify "normal" "Injecting Stage 4: Node Offline" "Sending online:false for Lab A (node-0f0101) to mark room stale immediately."
send_baseline_except "node-0f0101"
send_udp '{"v":1,"id":"node-0f0101","people_count":2,"ble_count":0,"sensors":{"temp_c":78.0},"floor":1,"hazard":"FIRE","room_name":"Lab A","online":false}'
sleep 1
check_status
sleep 3

# 5. Full Evacuation & Recovery to NORMAL
echo "[Stage 5] Full Evacuation & Sensor Recovery..."
for entry in "${NODES[@]}"; do
  IFS='|' read -r id floor name x y _ _ _ <<< "$entry"
  send_udp "{\"v\":1,\"id\":\"${id}\",\"people_count\":0,\"ble_count\":0,\"sensors\":{\"temp_c\":22.0},\"floor\":${floor},\"hazard\":\"NONE\",\"room_name\":\"${name}\",\"online\":true}"
done
sleep 1
check_status
#notify "low" "Simulation Complete — All Clear" "All 10 nodes online, evacuated, and returned to NORMAL."

echo "=== 10-Node Simulation Complete ==="
