# Live aircraft map

A separate Map tab renders current valid position snapshots from the existing authenticated /api/aircraft endpoint, with a saved receiver marker when /api/antenna returns a valid reference. No tracks, extrapolation, map server, libraries, SDR changes, or new data collection. The Map and aircraft table share the existing 3-second polling loop and are mutually exclusive. The API currently returns at most 64 aircraft, and the map discloses truncation. Altitude is the reported altitude in feet, not height AGL. Arrow orientation is reported ground track; unknown track uses a dot.

The default offline grid works without Internet. Show street map explicitly enables browser-only HTTPS raster tiles from OpenStreetMap, with attribution and normal browser cache behavior. The per-image origin referrer permits the tile service to see the page origin; tile indices reveal the viewed region. No aircraft payloads or credentials are sent to the tile service. CSP retains same-origin scripts and API connections, allowing only the specific tile host for images. No tile prefetch or persistent tile storage in ESP flash. OSM standard tile policy: https://operations.osmfoundation.org/policies/tiles/ . For sustained or large deployments choose a suitable tile provider or self-hosted tiles. Tiles are best-effort; browser access to the Internet is not required for position display.

Validation:
- Build and flash; authenticate; open Map; verify aircraft positions against the existing table and saved antenna location.
- Confirm missing positions are excluded, heading and altitude colors are correct, unknown altitude/track is handled, and no trails are drawn.
- Pan, zoom and center on desktop/mobile. Verify map data updates on the existing polling interval and other tabs do not poll the map.
- Test with and without optional street tiles, attribution, no Internet, logout and expired session.
- Verify 2 MS/s acquisition, USB/DSP drops and Beast forwarding remain unchanged.
- Independently merge/reconcile with the pending runtime MLAT PR; no changes to MLAT are included.
