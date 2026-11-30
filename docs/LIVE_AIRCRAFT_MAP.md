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

## NEXRAD overlay and altitude bands

The map adds a separate browser-side radar image layer between street tiles and aircraft icons, enabled by default at 50% opacity with an independent Hide/Show radar control. IEM current CONUS base reflectivity (`nexrad-n0q`) uses a five-minute-cache TMS endpoint documented at https://mesonet.agron.iastate.edu/ogc/ . Use north-origin XYZ rows directly, matching the street layer. Do not invert the Y coordinate: the IEM tile.py endpoint uses XYZ indexing despite its TMS name. Visible tiles are reused until a five-minute refresh bucket changes; no prefetch, no animation, no ESP HTTP requests, no API key. The displayed UTC time is the request bucket, not a verified observation time. Image errors are shown explicitly; transparent imagery is not proof of clear weather. Not for navigation. Browser IP and requested tile region are disclosed to IEM. Radar resets enabled on login; no new radar requests while logged out or outside Map. CSP adds only the radar host to img-src.

Altitude bands (reported feet, not AGL): below 5,000; 5,000–9,999; 10,000–14,999; 15,000–19,999; 20,000–24,999; 25,000–29,999; 30,000–34,999; 35,000–39,999; 40,000 and above. Unknown remains gray. Boundary values enter the higher band.

### Additional bench tests
- Open Map; radar and street layers default on. Compare identifiable precipitation with IEM current mosaic; confirm north/south alignment at several zoom levels and during pan. Aircraft remain above both layers.
- Verify one radar request per visible tile per five-minute bucket, no repeated radar requests during three-second aircraft polling, and no new radar requests when hidden or logged out. Pan and zoom request only visible tiles. Toggle radar and street layers independently.
- Confirm a new request bucket after five minutes and that failed tiles are labeled unavailable rather than interpreted as clear weather. Test Internet loss and recovery; aircraft positions must still update. Check mobile layout.
- Verify all nine legend colors at exact 5,000-ft boundaries and unknown altitude. Check aircraft selection/range behavior unchanged.
- Compare USB/DSP drops, 2 MS/s throughput, Beast forwarding and MLAT before/after; do not interrupt ongoing monitoring until ready to flash the separate test branch.

## Experimental unauthenticated radar landing page

The existing local-network-only root page opens a public weather-only map for unauthenticated visitors, with a Login button in the header. Initial setup still exposes the existing administrator initialization form when required. Authenticated sessions retain the dashboard and private Map tab. The same map DOM and rendering code are reused; the public branch returns before any aircraft or receiver markers are rendered. Public map starts at a generic continental-US center (39 N, 98 W, zoom 4), never uses saved antenna coordinates, and does not request geolocation. Pan/zoom, street/radar toggles and five-minute radar refresh are available without login. Public polling renders browser tiles only; no status, aircraft, antenna or configuration endpoint polling. The existing authentication state endpoint determines login/setup state. Successful logout reloads the page, clearing previously rendered private data; session expiry resets shared map state. No C/backend authentication changes, new endpoints, or remote Internet access. Existing root local-interface restriction and all management API session checks remain intact. Tile providers still receive requested regions as documented above. Public landing deliberately excludes aircraft, receiver location and range rings.

Validation: fresh private browser window opens weather map without login; inspect Network for no private API calls and verify direct unauthenticated access to /api/status, /api/aircraft, /api/antenna and /api/config is rejected. Confirm generic center regardless of stored antenna; verify login/initial setup, successful logout, session expiry, no private marker/ring/coordinate leakage on transition, no duplicate polling, five-minute radar refresh, offline behavior and mobile. Reconcile PR #28 shared HTML changes before merge, ensuring private range rings remain protected. Build/browser/security regression tests pending.
