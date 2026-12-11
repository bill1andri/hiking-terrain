# API Contract 
## Common Rules

* Always include units in field names(`_m, _c, _kmh, _min, _pct`)

* Timestamps use ISO 8601 (`2026-11-14T09:00`) in local Greece time(`Europe/Athens`)

* Errors always return {`"error": "..."`} : `400` for invalid input, `404` when there is no data for the requested place (Terrain: area or point outside the loaded DEM tile), `500` for an unexpected server error, `502` when Open_Meteo is unreachable.

* Breaking changes require a new path (`/api/v2/...`), never silent changes.

## Weather Service (`:8081`)

### GET /api/health
Response(`200 OK`)

`{"status": "ok"}`

### GET /api/conditions
Query parameters: `lat, lon, elevation, time`

Example: `GET /api/conditions?
lat=37.94&lon=23.82&elevation=1026&time=2026-11-14T09:00`

Response(`200 OK`):
{
  "location": { "lat": 37.94, "lon": 23.82, "elevation_m": 1026 },
  "time": "2026-11-14T09:00",
  "temperature_c": 8.4,
  "feels_like_c": 3.1,
  "wind_kmh": 22,
  "gusts_kmh": 41,
  "precip_probability_pct": 20,
  "sunset": "2026-11-14T17:12",
  "daylight_left_min": 492,
  "verdict": "CAUTION",
  "reasons": ["Gusts above 40 km/h"],
  "source": "Open-Meteo"
}

### POST /api/assess
Request body:
{
  "start_time": "2026-11-14T09:00",
  "duration_min": 240,
  "points": [
    { "lat": 37.97, "lon": 23.80, "elevation_m": 420 },
    { "lat": 37.94, "lon": 23.82, "elevation_m": 1026 }
  ]
}

Response(`200 OK`):
{
  "verdict": "CAUTION",
  "finishes_before_sunset": true,
  "sunset": "2026-11-14T17:12",
  "margin_min": 252,
  "reasons": ["Gusts above 40 km/h"]
}

## Terrain Service (`:8080`)

Elevation data: SRTM 1 arc-second DEM (about 30 m between points), tile `N37E023`
(latitude 37–38° N, longitude 23–24° E). Every response, errors included, is JSON and
carries the header `Access-Control-Allow-Origin: http://localhost:5500` for the frontend.

Run it from the `backend/` folder (`./build/server`): it loads `data/dem/N37E023.hgt`
with a relative path and does not start if the file is missing.

### GET /api/health
Response (`200 OK`):

```json
{"status": "ok"}
```

### GET /api/slopes
The steepest points inside a lat/lon window, steepest first. Points are at least 100 m
apart, so one cliff gives one point.

Query parameters:

| Name | Required | Meaning |
| --- | --- | --- |
| `minLat`, `maxLat` | yes | south and north edge, degrees, `minLat < maxLat` |
| `minLon`, `maxLon` | yes | west and east edge, degrees, `minLon < maxLon` |
|  |  | each side of the window (`maxLat - minLat`, `maxLon - minLon`) can be at most `0.1` degrees (about 11 km) |
| `limit` | no | maximum number of points, whole number `>= 1`; default `20`, values above `100` are capped at `100` |

Example: `GET /api/slopes?minLat=37.92&maxLat=37.96&minLon=23.80&maxLon=23.84&limit=2`

Response (`200 OK`):

```json
{
  "count": 2,
  "window": { "minLat": 37.92, "maxLat": 37.96, "minLon": 23.80, "maxLon": 23.84 },
  "points": [
    { "lat": 37.94583, "lon": 23.80000, "elevation_m": 681, "slope_deg": 67.3, "difficulty": "very_steep" },
    { "lat": 37.94639, "lon": 23.80139, "elevation_m": 666, "slope_deg": 65.3, "difficulty": "very_steep" }
  ]
}
```

`difficulty` is one of `easy` (< 10°), `moderate` (10–20°), `steep` (20–30°), `very_steep` (≥ 30°).
`points` is an empty array `[]` when nothing is found. `count` always equals the length of `points`.

Errors:

| Status | When | Example `error` |
| --- | --- | --- |
| `400` | a parameter is missing, not a number, `nan`/`inf`, or out of range | `missing parameter: maxLon` |
| `400` | `minLat >= maxLat`, `minLon >= maxLon`, or the window is smaller than 2×2 points | `cropToGrid: window too small: 1x145 points, need at least 2x2` |
| `400` | a side of the window is larger than `0.1` degrees | `window too large: max 0.100000 degrees per side` |
| `400` | `limit` is not a whole number `>= 1` | `limit must be a whole number >= 1, got '2.5'` |
| `404` | the window is (partly) outside the loaded tile | `latLonToIndex: point (38.200000, 23.700000) is outside tile` |
| `500` | no elevation data (void) inside the window, or another server error | `internal server error` |

### GET /api/elevation
Elevation of the grid point nearest to a location.

Query parameters: `lat`, `lon` (both required, degrees)

Example: `GET /api/elevation?lat=37.9464&lon=23.8144`

Response (`200 OK`):

```json
{ "lat": 37.9464, "lon": 23.8144, "elevation_m": 1025 }
```

Errors:

| Status | When | Example `error` |
| --- | --- | --- |
| `400` | `lat` or `lon` is missing, not a number, or outside [-90, 90] / [-180, 180] | `missing parameter: lon` |
| `404` | the point is outside the loaded tile | `latLonToIndex: point (38.170000, 23.700000) is outside tile` |
| `404` | no elevation data at this point (void) | `no elevation data at this point` |
