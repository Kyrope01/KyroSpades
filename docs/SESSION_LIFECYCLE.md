# Session, map and shutdown lifecycle

Use this checklist whenever adding state, threads, GL objects or packet state.

## Connection lifecycle

1. **Connect attempt starts** (`network_connect`, `network_connect_room`)
   - reset previous session extension state;
   - free/drop previous map transfer buffers.
2. **Connected**
   - set transport, network flags, protocol version, client key address.
3. **Disconnect event / `network_disconnect()`**
   - stop/demo-close if needed;
   - reset every extension connection state;
   - clear map transfer flags;
   - free map transfer buffer;
   - clear temporary renderer/UI state as appropriate.
4. **Demo playback**
   - `demo_playback_close()` clears connection + map-transfer flags;
   - resets stateful extensions used during playback.

## Map start lifecycle

Survives Map Start:
- negotiated extensions;
- config/settings;
- connection identity/client keys;
- Edit Mode per-player state (server resends/states rules);
- Daytime/Weather `Time`.

Resets on Map Start:
- map chunks/decompression buffer;
- pings/marks, particles, blood/damage numbers, corpses;
- flashlight on/off states (beam configs persist per spec);
- teamplay pings/marks;
- local render caches.

## Shutdown lifecycle (`deinit()` in `main.c`)

Order matters:
1. stop/join worker threads that read game/HUD state (updater, ping, chat
   history, TD server, map/chunk workers);
2. disconnect network;
3. deinit modules/GL resources while GL context still exists;
4. destroy window/context last.

New threads must document how they are joined and which state they may touch.
New lazy GL objects must expose a deinit or be destroyed by their owning
module before `window_deinit()`.

## Weather state

- Weather ambience and lightning are gameplay-world state:
  - start only when the world is actually rendered (not during map transfer,
    daytime-sky hold, loading screen, or main menu);
  - stop/fade rain, snow-storm, and dust-storm loops on map transfer/menu;
  - reset/decay lightning flash state when leaving the rendered world.
- `snowstorm_deinit`, `duststorm_deinit`, and `sky_deinit` free their
  tesselators; keep storm particle pools and lightning bolt geometry reset on
  shutdown.
