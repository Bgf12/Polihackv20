/*
 * Credentials template. To use real values:
 *   copy secrets.example.h secrets.h   (secrets.h is git-ignored)
 * then edit secrets.h. If secrets.h is missing, these placeholders are used
 * and the build prints a warning.
 */
#pragma once

/* ---- Router (2.4 GHz, WPA2-PSK) -------------------------------------- */
#define SECRET_ROUTER_SSID      "CHANGE_ME_SSID"
#define SECRET_ROUTER_PASSWORD  "CHANGE_ME_PASSWORD"
/* Router channel 1..13, or 0 = let the mesh scan for the router's channel */
#define SECRET_ROUTER_CHANNEL   0

/* ---- Mesh ------------------------------------------------------------- */
/* 6-byte mesh ID: all nodes with the same ID form one mesh */
#define SECRET_MESH_ID          { 0x77, 0x77, 0x77, 0x77, 0x77, 0x77 }
/* Password between mesh nodes (WPA2, 8..63 characters) */
#define SECRET_MESH_AP_PASSWORD "CHANGE_ME_MESH_PW"
