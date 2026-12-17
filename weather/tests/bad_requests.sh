#!/usr/bin/env bash
set -u

BASE_URL="${1:-http://127.0.0.1:8081}"
FAILURES=0

check_400() {
    local name="$1"
    shift
    local status
    status=$(curl -s -o /tmp/weather_bad_resp.json -w "%{http_code}" "$@")
    if [ "$status" != "400" ]; then
        echo "FAIL [$name]: expected 400, got $status (body: $(cat /tmp/weather_bad_resp.json))"
        FAILURES=$((FAILURES + 1))
    else
        echo "PASS [$name]: 400 -> $(cat /tmp/weather_bad_resp.json)"
    fi
}

# GET /api/conditions bad requests
check_400 "missing_params" \
    "$BASE_URL/api/conditions?lat=37.94"

check_400 "lat_out_of_range" \
    "$BASE_URL/api/conditions?lat=95&lon=23.82&elevation=1026&time=2026-12-18T09:00"

check_400 "lat_trailing_garbage" \
    "$BASE_URL/api/conditions?lat=37.94abc&lon=23.82&elevation=1026&time=2026-12-18T09:00"

check_400 "lon_out_of_range" \
    "$BASE_URL/api/conditions?lat=37.94&lon=200&elevation=1026&time=2026-12-18T09:00"

check_400 "elevation_out_of_range" \
    "$BASE_URL/api/conditions?lat=37.94&lon=23.82&elevation=99999&time=2026-12-18T09:00"

check_400 "invalid_time_format" \
    "$BASE_URL/api/conditions?lat=37.94&lon=23.82&elevation=1026&time=not-a-date"

check_400 "time_outside_forecast" \
    "$BASE_URL/api/conditions?lat=37.94&lon=23.82&elevation=1026&time=2020-01-01T09:00"

# POST /api/assess bad requests
check_400 "malformed_json" \
    -X POST -H "Content-Type: application/json" -d '{bad json' \
    "$BASE_URL/api/assess"

check_400 "empty_points" \
    -X POST -H "Content-Type: application/json" \
    -d '{"start_time":"2026-12-18T09:00","duration_min":120,"points":[]}' \
    "$BASE_URL/api/assess"

check_400 "negative_duration" \
    -X POST -H "Content-Type: application/json" \
    -d '{"start_time":"2026-12-18T09:00","duration_min":-10,"points":[{"lat":37.94,"lon":23.82,"elevation_m":1026}]}' \
    "$BASE_URL/api/assess"

check_400 "point_bad_elevation" \
    -X POST -H "Content-Type: application/json" \
    -d '{"start_time":"2026-12-18T09:00","duration_min":120,"points":[{"lat":37.94,"lon":23.82,"elevation_m":15000}]}' \
    "$BASE_URL/api/assess"

# Build JSON with 201 points (limit is 200)
MANY_POINTS=$(python3 -c 'import json; print(json.dumps({"start_time":"2026-12-18T09:00","duration_min":60,"points":[{"lat":37.94,"lon":23.82,"elevation_m":1000}]*201}))')
check_400 "too_many_points" \
    -X POST -H "Content-Type: application/json" -d "$MANY_POINTS" \
    "$BASE_URL/api/assess"

rm -f /tmp/weather_bad_resp.json

if [ "$FAILURES" -eq 0 ]; then
    echo "All bad request tests returned 400!"
    exit 0
fi
exit 1