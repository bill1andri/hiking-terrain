#include "WeatherServer.hpp"
#include "Atmosphere.hpp"
#include "SafetyRules.hpp"
#include "httplib.h"
#include "json.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <iostream>
#include <stdexcept>

//Helper function: rounds a double to 1 decimal place for clean JSON output
static double round1(double v) {
    double r = std::round(v * 10.0) / 10.0;
    return (r == 0.0) ? 0.0 : r;
}

//Helper function: adds CORS headers and sends a JSON response
static void sendJson(httplib::Response& res, int status, const nlohmann::json& body, const std::string& allowed_origin) {
    res.status = status;
    res.set_header("Access-Control-Allow-Origin", allowed_origin);
    res.set_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
    res.set_header("Access-Control-Allow-Headers", "Content-Type");
    res.set_content(body.dump(), "application/json");
}

//Helper function: sends a standardized {"error": "..."} JSON response
static void sendError(httplib::Response& res, int status, const std::string& message, const std::string& allowed_origin) {
    sendJson(res, status, nlohmann::json{{"error", message}}, allowed_origin);
}

//Strict double parser: rejects empty strings, trailing garbage ("12abc"), and NaN/Inf.
static bool parseDoubleStrict(const std::string& s, double& out) {
    if(s.empty()) return false;
    try {
        std::size_t pos = 0;
        double val = std::stod(s, &pos);
        if(pos != s.size() || !std::isfinite(val)) {
            return false;
        }
        out = val;
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

//Validates ISO 8601 local timestamp format: "YYYY-MM-DDTHH:MM"(16 chars).
static bool isValidIsoTime(const std::string& t) {
    if(t.size() != 16) return false;
    if(t[4] != '-' || t[7] != '-' || t[10] != 'T' || t[13] != ':') return false;

    for(std::size_t i = 0; i < t.size(); i++) {
        if(i == 4 || i == 7 || i == 10 || i == 13) continue;
        if(!std::isdigit(static_cast<unsigned char>(t[i]))) return false;
    }

    int month = std::stoi(t.substr(5, 2));
    int day  = std::stoi(t.substr(8, 2));
    int hour = std::stoi(t.substr(11, 2));
    int minute = std::stoi(t.substr(14, 2));

    return month >= 1 && month <= 12 && day >= 1 && day <= 31 && hour >= 0 && hour <= 23 && minute >= 0 && minute <= 59;
}

// Computes remaining daylight minutes from an ISO timestamp relative to the matched hour's sunset.
static int computeDaylightLeftForTime(const HourlyForecast& match, const std::string& iso_time) {
    if(match.daylight_left_min <= 0) return 0;
    int minute_offset = std::stoi(iso_time.substr(14, 2));
    return std::max(0, match.daylight_left_min - minute_offset);
}

// Great-circle distance in kilometers between two lat/lon coordinates (Haversine formula).
static double haversineKm(double lat1, double lon1, double lat2, double lon2) {
    constexpr double EARTH_RADIUS_KM = 6371.0;
    constexpr double DEG_TO_RAD = 3.14159265358979323846 / 180.0;

    double dlat = (lat2 - lat1) * DEG_TO_RAD;
    double dlon = (lon2 - lon1) * DEG_TO_RAD;
    double rlat1 = lat1 * DEG_TO_RAD;
    double rlat2 = lat2 * DEG_TO_RAD;

    double a = std::sin(dlat / 2.0) * std::sin(dlat / 2.0) +
               std::cos(rlat1) * std::cos(rlat2) * std::sin(dlon / 2.0) * std::sin(dlon / 2.0);
    double c = 2.0 * std::atan2(std::sqrt(a), std::sqrt(1.0 - a));
    return EARTH_RADIUS_KM * c;
}

// Extracts a finite number from a JSON object field; rejects missing, non-numeric, or non-finite values.
static bool getFiniteJsonDouble(const nlohmann::json& obj, const char* key, double& out) {
    if(!obj.contains(key) || !obj[key].is_number()) return false;
    double val = obj[key].get<double>();
    if(!std::isfinite(val)) return false;
    out = val;
    return true;
}

// Merges point assessment into overall route assessment, keeping the worst verdict and unique reasons.
static void mergeAssessment(Assessment& overall, const Assessment& point_result) {
    if(point_result.verdict == Verdict::NoGo) {
        overall.verdict = Verdict::NoGo;
    } else if(point_result.verdict == Verdict::Caution && overall.verdict == Verdict::Go) {
        overall.verdict = Verdict::Caution;
    }

    for(const std::string& reason : point_result.reasons) {
        if(std::find(overall.reasons.begin(), overall.reasons.end(), reason) == overall.reasons.end()) {
            overall.reasons.push_back(reason);
        }
    }
}

struct RoutePoint {
    double lat = 0.0;
    double lon = 0.0;
    double elevation_m = 0.0;
};

struct SampledForecast {
    double lat = 0.0;
    double lon = 0.0;
    HourlyForecast hour;
};

// Finds the hourly forecast entry matching the YYYY-MM-DDTHH
static const HourlyForecast* findMatchingHour(const std::vector<HourlyForecast>& hours, const std::string& iso_time) {
    std::string hour_prefix = iso_time.substr(0, 13);
    for(const auto& h : hours) {
        if(h.time.size() >= 13 && h.time.substr(0, 13) == hour_prefix) {
            return &h;
        }
    }

    return nullptr;
}

//Fetches forecast through the thread-safe cache, falling back to Open-Meteo on miss.
static std::vector<HourlyForecast> fetchWithCache(OpenMeteoClient& client, ForecastCache& cache, double lat, double lon, std::optional<double> elevation_m) {
    if(auto cached = cache.get(lat, lon, elevation_m)) {
        return *cached;
    }

    auto fresh = client.fetchForecast(lat, lon, elevation_m, 2);
    cache.put(lat, lon, elevation_m, fresh);

    return fresh;
}

WeatherServer::WeatherServer(int port, const std::string& allowed_origin, std::chrono::seconds cache_ttl, const std::string& open_meteo_url)
        : port_(port), allowed_origin_(allowed_origin), client_(open_meteo_url, 5), cache_(cache_ttl), limiter_(30, std::chrono::seconds(60)) 
{
    if(port_ <= 0 || port > 65535) {
        throw std::invalid_argument("Port out of range[1, 65535]");
    }
}

bool WeatherServer::start(const std::string& host) {
    httplib::Server svr;

    //Security: cap incoming request body size at 64KB.
    svr.set_payload_max_length(64*1024);

    //Handle CORS preflight requests from browsers.
    svr.Options("/api/.*", [this](const httplib::Request&, httplib::Response& res) {
        res.status = 204;
        res.set_header("Access-Control-Allow-Origin", allowed_origin_);
        res.set_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
        res.set_header("Access-Control-Allow-Headers", "Content-Type");
    });

    //1. Health check(exempt from rate limiting).
    svr.Get("/api/health", [this](const httplib::Request&, httplib::Response& res) {
        sendJson(res, 200, nlohmann::json{{"status", "ok"}}, allowed_origin_);
    });

    //2. Point weather conditions & safety verdict.
    svr.Get("/api/conditions", [this](const httplib::Request& req, httplib::Response& res) {
        if(!limiter_.allow(req.remote_addr)) {
            sendError(res, 429, "Rate limit exceeded. Try again later.", allowed_origin_);
            return;
        }

        if(!req.has_param("lat") || !req.has_param("lon") || !req.has_param("elevation") || !req.has_param("time")) {
            sendError(res, 400, "Missing required query parameters: lat, lon, elevation, time", allowed_origin_);
            return;
        }

        double lat = 0.0, lon = 0.0, elevation = 0.0;
        if(!parseDoubleStrict(req.get_param_value("lat"), lat) || lat < -90.0 || lat > 90.0) {
            sendError(res, 400, "Invalid 'lat': must be in [-90, 90]", allowed_origin_);
            return;
        }
        if(!parseDoubleStrict(req.get_param_value("lon"), lon) || lon < -180.0 || lon > 180.0) {
            sendError(res, 400, "Invalid 'lon': must be in [-180, 180]", allowed_origin_);
            return;
        }
        if(!parseDoubleStrict(req.get_param_value("elevation"), elevation) || elevation < -500.0 || elevation > 9000.0) {
            sendError(res, 400, "Invalid 'elevation': must be in [-500, 9000]", allowed_origin_);
            return;
        }

        std::string time_str = req.get_param_value("time");
        if(!isValidIsoTime(time_str)) {
            sendError(res, 400, "Invalid 'time': expected ISO 8601 format YYYY-MM-DDTHH:MM", allowed_origin_);
            return;
        }

        std::vector<HourlyForecast> hours;
        try {
            hours = fetchWithCache(client_, cache_, lat, lon, elevation);
        } catch (const std::exception& e) {
            std::cerr << "[WeatherServer] Upstream error in /api/conditions: " << e.what() << "\n";
            sendError(res, 502, "Weather upstream service unavailable", allowed_origin_);
            return;
        }

        const HourlyForecast* match = findMatchingHour(hours, time_str);
        if(!match) {
            sendError(res, 400, "Requested 'time' is outside the available 2-day forecast range", allowed_origin_);
            return;
        }

        int daylight_left_min = computeDaylightLeftForTime(*match, time_str);

        try {
            double temp_c = temperatureAtElevation(match->conditions.temperature_c, match->conditions.elevation_m, elevation);
            double feels_like = windChill(temp_c, match->conditions.wind_kmh);
            Assessment assessment = evaluateSafety(match->conditions, elevation, daylight_left_min);

            nlohmann::json body = {
                {"location", {{"lat", lat}, {"lon", lon}, {"elevation_m", elevation}}},
                {"time", time_str},
                {"temperature_c", round1(temp_c)},
                {"feels_like_c", round1(feels_like)},
                {"wind_kmh", round1(match->conditions.wind_kmh)},
                {"gusts_kmh", round1(match->conditions.gusts_kmh)},
                {"precip_probability_pct", match->conditions.precip_probability_pct},
                {"sunset", match->sunset},
                {"daylight_left_min", daylight_left_min},
                {"verdict", toString(assessment.verdict)},
                {"reasons", assessment.reasons},
                {"source", "Open-Meteo"}
            };
            sendJson(res, 200, body, allowed_origin_);
        } catch (const std::exception& e) {
            std::cerr << "[WeatherServer] Evaluation error in /api/conditions: " << e.what() << "\n";
            sendError(res, 502, "Invalid weather data received from upstream", allowed_origin_);
        }
    });

    //3. Route-wide safety assessment with spatial sampling along route points.
    svr.Post("/api/assess", [this](const httplib::Request& req, httplib::Response& res) {
        if(!limiter_.allow(req.remote_addr)) {
            sendError(res, 429, "Rate limit exceeded. Try again later.", allowed_origin_);
            return;
        }

        constexpr std::size_t MAX_BODY_BYTES = 64 * 1024;
        constexpr std::size_t MAX_POINTS = 200;
        constexpr double SAMPLE_DISTANCE_KM = 3.0;

        if(req.body.empty() || req.body.size() > MAX_BODY_BYTES) {
            sendError(res, 400, "Invalid request body size", allowed_origin_);
            return;
        }

        nlohmann::json payload;
        try {
            payload = nlohmann::json::parse(req.body);
        } catch (const nlohmann::json::exception&) {
            sendError(res, 400, "Malformed JSON request body", allowed_origin_);
            return;
        }

        if(!payload.is_object()) {
            sendError(res, 400, "Request body must be a JSON object", allowed_origin_);
            return;
        }

        // Validate start_time
        if(!payload.contains("start_time") || !payload["start_time"].is_string()) {
            sendError(res, 400, "Missing or invalid 'start_time'", allowed_origin_);
            return;
        }
        std::string start_time = payload["start_time"].get<std::string>();
        if(!isValidIsoTime(start_time)) {
            sendError(res, 400, "Invalid 'start_time': expected ISO 8601 format YYYY-MM-DDTHH:MM", allowed_origin_);
            return;
        }

        // Validate duration_min
        if(!payload.contains("duration_min") || !payload["duration_min"].is_number_integer()) {
            sendError(res, 400, "Missing or invalid 'duration_min'", allowed_origin_);
            return;
        }
        int duration_min = payload["duration_min"].get<int>();
        if(duration_min < 0 || duration_min > 1440) {
            sendError(res, 400, "'duration_min' must be in [0, 1440]", allowed_origin_);
            return;
        }

        // Validate points array
        if(!payload.contains("points") || !payload["points"].is_array() ||
           payload["points"].empty() || payload["points"].size() > MAX_POINTS) {
            sendError(res, 400, "'points' must be a non-empty array with at most 200 points", allowed_origin_);
            return;
        }

        std::vector<RoutePoint> points;
        points.reserve(payload["points"].size());
        for(std::size_t i = 0; i < payload["points"].size(); i++) {
            const auto& item = payload["points"][i];
            if(!item.is_object()) {
                sendError(res, 400, "Each route point must be a JSON object", allowed_origin_);
                return;
            }
            RoutePoint pt;
            if(!getFiniteJsonDouble(item, "lat", pt.lat) || pt.lat < -90.0 || pt.lat > 90.0 ||
               !getFiniteJsonDouble(item, "lon", pt.lon) || pt.lon < -180.0 || pt.lon > 180.0 ||
               !getFiniteJsonDouble(item, "elevation_m", pt.elevation_m) ||
               pt.elevation_m < -500.0 || pt.elevation_m > 9000.0) {
                sendError(res, 400, "Invalid coordinates or elevation in route point", allowed_origin_);
                return;
            }
            points.push_back(pt);
        }

        // Sample weather forecasts spatially (at most once every few kilometers).
        std::vector<SampledForecast> samples;
        for(const auto& pt : points) {
            bool need_sample = samples.empty() ||
                haversineKm(samples.back().lat, samples.back().lon, pt.lat, pt.lon) >= SAMPLE_DISTANCE_KM;
            if(!need_sample) continue;

            std::vector<HourlyForecast> hours;
            try {
                hours = fetchWithCache(client_, cache_, pt.lat, pt.lon, std::nullopt);
            } catch (const std::exception& e) {
                std::cerr << "[WeatherServer] Upstream error in /api/assess: " << e.what() << "\n";
                sendError(res, 502, "Weather upstream service unavailable", allowed_origin_);
                return;
            }

            const HourlyForecast* match = findMatchingHour(hours, start_time);
            if(!match) {
                sendError(res, 400, "Requested 'start_time' is outside the available 2-day forecast range", allowed_origin_);
                return;
            }

            samples.push_back(SampledForecast{pt.lat, pt.lon, *match});
        }

        // Evaluate safety at every point using its nearest sampled forecast and exact elevation.
        Assessment overall;
        for(const auto& pt : points) {
            const SampledForecast* nearest = &samples.front();
            double best_dist = haversineKm(pt.lat, pt.lon, nearest->lat, nearest->lon);
            for(std::size_t s = 1; s < samples.size(); s++) {
                double d = haversineKm(pt.lat, pt.lon, samples[s].lat, samples[s].lon);
                if(d < best_dist) {
                    best_dist = d;
                    nearest = &samples[s];
                }
            }

            int daylight_left = computeDaylightLeftForTime(nearest->hour, start_time);
            try {
                Assessment pt_res = evaluateSafety(
                    nearest->hour.conditions, pt.elevation_m, daylight_left, duration_min);
                mergeAssessment(overall, pt_res);
            } catch (const std::exception& e) {
                std::cerr << "[WeatherServer] Evaluation error in /api/assess: " << e.what() << "\n";
                sendError(res, 502, "Invalid weather data received from upstream", allowed_origin_);
                return;
            }
        }

        int start_daylight = computeDaylightLeftForTime(samples.front().hour, start_time);
        int margin_min = start_daylight - duration_min;
        bool finishes_before_sunset = (start_daylight > 0 && margin_min >= 0);

        nlohmann::json body = {
            {"verdict", toString(overall.verdict)},
            {"finishes_before_sunset", finishes_before_sunset},
            {"sunset", samples.front().hour.sunset},
            {"margin_min", margin_min},
            {"reasons", overall.reasons}
        };
        sendJson(res, 200, body, allowed_origin_);
    });

    std::cout << "WeatherServer listening on http://" << host << ":" << port_ << "\n";
    return svr.listen(host, port_);
}