# Live aircraft map

A separate Map tab renders current valid position snapshots from the existing authenticated /api/aircraft endpoint, with a saved receiver marker when /api/antenna returns a valid reference. No tracks, extrapolation, map server, libraries, SDR changes, or new data collection. The Map and aircraft table share the existing 3-second polling loop and are mutually exclusive. The API currently returns at most 64 aircraft, and the map discloses truncation. Altitude is the reported altitude in feet, not height AGL. Arrow orientation is reported ground track; unknown track uses a dot.

Street tiles are enabled by default when the authenticated Map tab is opened. Street tiles are always enabled; the manual street-map toggle is removed. The offline grid works without Internet. Tiles are displayed, with attribution and normal browser cache behavior. The per-image origin referrer permits the tile service to see the page origin; tile indices reveal the viewed region. No aircraft payloads or credentials are sent to the tile service. CSP retains same-origin scripts and API connections, allowing only the specific tile host for images. No tile prefetch or persistent tile storage in ESP flash. OSM standard tile policy: https://operations.osmfoundation.org/policies/tiles/ . For sustained or large deployments choose a suitable tile provider or self-hosted tiles. Tiles are best-effort; browser access to the Internet is not required for position display.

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
3. Check roads and attribution. Verify street tiles remain enabled while toggling radar and range rings; check offline grid fallback with Internet disconnected. Repeat on mobile. No tracks should accumulate.
4. Switch Dashboard/Map/Receiver; confirm aircraft updates stop on unrelated tabs. In browser developer tools Network, verify only one `/api/aircraft` request per polling cycle when visible, and no tile requests while logged out, before opening Map, or outside the visible map. Log out; map state resets and street tiles default to enabled next session.
5. Compare 2 MS/s acquisition, USB/DSP drop counters and Beast forwarding before and after 15 minutes with Map open. Check the test PiAware MLAT report; no need to change production feeder or toggle MLAT during map validation.
6. Reboot normally and confirm saved Beast/MLAT preferences and map functionality remain intact.

## NEXRAD overlay and altitude bands

The map adds a separate browser-side radar image layer between street tiles and aircraft icons, enabled by default at 50% opacity with an independent Hide/Show radar control. IEM current CONUS base reflectivity (`nexrad-n0q`) uses a five-minute-cache TMS endpoint documented at https://mesonet.agron.iastate.edu/ogc/ . Use north-origin XYZ rows directly, matching the street layer. Do not invert the Y coordinate: the IEM tile.py endpoint uses XYZ indexing despite its TMS name. Visible tiles are reused until a five-minute refresh bucket changes; no prefetch, no animation, no ESP HTTP requests, no API key. The displayed UTC time is the request bucket, not a verified observation time. Image errors are shown explicitly; transparent imagery is not proof of clear weather. Not for navigation. Browser IP and requested tile region are disclosed to IEM. Radar resets enabled on login; no new radar requests while logged out or outside Map. CSP adds only the radar host to img-src.

Altitude bands (reported feet, not AGL): below 5,000; 5,000–9,999; 10,000–14,999; 15,000–19,999; 20,000–24,999; 25,000–29,999; 30,000–34,999; 35,000–39,999; 40,000 and above. Unknown remains gray. Boundary values enter the higher band.

### Additional bench tests
- Open Map; radar and street layers default on. Compare identifiable precipitation with IEM current mosaic; confirm north/south alignment at several zoom levels and during pan. Aircraft remain above both layers.
- Verify one radar request per visible tile per five-minute bucket, no repeated radar requests during three-second aircraft polling, and no new radar requests when hidden or logged out. Pan and zoom request only visible tiles. Toggle radar and street layers independently.
- Confirm a new request bucket after five minutes and that failed tiles are labeled unavailable rather than interpreted as clear weather. Test Internet loss and recovery; aircraft positions must still update. Check mobile layout.
- Verify all nine legend colors at exact 5,000-ft boundaries and unknown altitude. Check aircraft selection/range behavior unchanged.
- Compare USB/DSP drops, 2 MS/s throughput, Beast forwarding and MLAT before/after; do not interrupt ongoing monitoring until ready to flash the separate test branch.

## Receiver range rings

Default-visible dashed geographic range rings centered on the saved receiver position. The 50, 100, 150 and 200 NM labels indicate **radius**, i.e. distance from the receiver. Rings use spherical great-circle destination points (2-degree bearing spacing), projected using the existing Web Mercator map and drawn above street/radar imagery but below aircraft markers. Range-ring visibility has an independent toggle; no additional API, network requests, or firmware acquisition changes. Rings are omitted without a valid receiver position. Labels are placed on visible ring points when space permits; the viewport clips rings naturally when zoomed or panned.

Validation: verify ring labels and center, compare a known aircraft range against the labeled ring radii, pan/zoom, toggle radar/range rings independently, resize on mobile, and test no configured receiver location. Verify logout clears rings and that USB/DSP/Beast/MLAT remain unchanged. Build and browser validation pending.

## Experimental public aircraft map landing page

Unauthenticated local-network visitors see live aircraft positions, receiver marker, receiver-centered range rings, street tiles and NEXRAD, with Login in the header. Aircraft selection shows callsign, altitude, speed and available distance. Receiver coordinates are intentionally public within the existing local-network restrictions; use generic continental-US center only when no receiver location is available. The existing read-only GET /api/aircraft snapshot is available without session authentication, using the existing local-interface and Host validation. New GET /api/map/receiver exposes only position_valid and latitude/longitude. GET /api/antenna and all status/configuration/diagnostics/mutation routes retain session checks; no CORS relaxation or remote access. Public clients poll aircraft every three seconds when visible, receiver location initially and every 30 seconds, and radar tiles every five minutes. Login switches to the authenticated dashboard; logout reloads to the live landing map. PR #28 is merged into main (four radius rings).

Validation: incognito window opens full map and shows stored receiver marker/rings without login; compare aircraft selection and updates with authenticated map. Verify public GET /api/aircraft and /api/map/receiver succeed locally, while unauthenticated GET /api/status, /api/antenna, /api/config and mutation requests are rejected. Test invalid Host/nonlocal source rejection, login/setup/logout/session expiry, no duplicate polling, mobile and offline fallback. Monitor receiver throughput with multiple viewers; build and hardware/security validation pending.

### Landing page control refinement
Street tiles are always enabled (offline grid fallback remains). Range rings default visible and can be hidden or restored independently of radar on either public or authenticated map. Visibility resets to enabled on authentication transitions or reload. User confirmed the expected unauthenticated endpoint HTTP statuses and all 16 initial functional/regression checklist items. Retest both toggles, pan/zoom, refresh and authentication transitions after this change.
