# Live aircraft map

A separate Map tab renders current valid position snapshots from the existing authenticated /api/aircraft endpoint, with a saved receiver marker when /api/antenna returns a valid reference. No tracks, extrapolation, map server, libraries, SDR changes, or new data collection. The Map and aircraft table share the existing 3-second polling loop and are mutually exclusive. The API currently returns at most 64 aircraft, and the map discloses truncation. Altitude is the reported altitude in feet, not height AGL. Arrow orientation is reported ground track; unknown track uses a dot.

Street tiles are enabled by default when the authenticated Map tab is opened. Hide street map disables browser-only HTTPS raster tiles from OpenStreetMap; Show street map restores them. The offline grid works without Internet. Tiles are displayed, with attribution and normal browser cache behavior. The per-image origin referrer permits the tile service to see the page origin; tile indices reveal the viewed region. No aircraft payloads or credentials are sent to the tile service. CSP retains same-origin scripts and API connections, allowing only the specific tile host for images. No tile prefetch or persistent tile storage in ESP flash. OSM standard tile policy: https://operations.osmfoundation.org/policies/tiles/ . For sustained or large deployments choose a suitable tile provider or self-hosted tiles. Tiles are best-effort; browser access to the Internet is not required for position display.

Validation:
- Build and flash; authenticate; open Map; verify aircraft positions against the existing table and saved antenna location.
- Confirm missing positions are excluded, heading and altitude colors are correct, unknown altitude/track is handled, and no trails are drawn.
- Pan, zoom and center on desktop/mobile. Verify map data updates on the existing polling interval and other tabs do not poll the map.
- Test with and without optional street tiles, attribution, no Internet, logout and expired session.
- Verify 2 MS/s acquisition, USB/DSP drops and Beast forwarding remain unchanged.
- Regression: PR #25 is now incorporated from main. Check Beast and MLAT controls, saved settings, auto-start eligibility and continued forwarding without changing configuration. Map is independent of MLAT.

## Bench test sequence

1. Use the existing configured receiver and isolated DietPi test feeder. Do not erase flash/NVS. Record baseline status in System > Advanced Diagnostics and serial monitor.
2. Open Map and verify street tiles appear by default. Confirm receiver marker, current positions, colors and selected aircraft readout; compare positions with authenticated `/api/aircraft` in a separate browser tab. Pan, zoom and recenter.
3. Check roads and attribution. Hide street map and confirm grid remains usable, then restore tiles. Repeat on mobile. No tracks should accumulate.
4. Switch Dashboard/Map/Receiver; confirm aircraft updates stop on unrelated tabs. In browser developer tools Network, verify only one `/api/aircraft` request per polling cycle when visible, and no tile requests while logged out, before opening Map, or while street tiles are disabled. Log out; map state resets and street tiles default to enabled next session.
5. Compare 2 MS/s acquisition, USB/DSP drop counters and Beast forwarding before and after 15 minutes with Map open. Check the test PiAware MLAT report; no need to change production feeder or toggle MLAT during map validation.
6. Reboot normally and confirm saved Beast/MLAT preferences and map functionality remain intact.
