// Thread-safe in-memory forecast cache with per-entry TTL expiration.
#include "Cache.hpp"
#include <cmath>
#include <iomanip>
#include <sstream>

// Initializes the cache with the given time-to-live duration.
ForecastCache::ForecastCache(std::chrono::seconds ttl) : ttl_(ttl) {}

// Builds a cache key by rounding coordinates to 2 decimal places (~1 km grid) and appending elevation.
std::string ForecastCache::makeKey(double lat, double lon, std::optional<double> elevation_m) {
    double r_lat = std::round(lat * 100.0) / 100.0;
    double r_lon = std::round(lon * 100) / 100.0;
    // Normalize -0.0 to +0.0 so near-zero negative/positive coordinates share one key.
    if(r_lat == 0.0) r_lat = 0.0;
    if(r_lon == 0.0) r_lon = 0.0;

    std::ostringstream oss;
    oss << std::fixed << std::setprecision(2) << r_lat << "," << r_lon << ":";
    if(elevation_m.has_value()) {
        oss << static_cast<int>(std::round(*elevation_m));
    } else {
        oss << "auto";
    }

    return oss.str();
}

// Looks up a cached forecast under a mutex lock, evicting and returning nullopt if expired.
std::optional<std::vector<HourlyForecast>> ForecastCache::get(double lat, double lon, std::optional<double> elevation_m) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::string key = makeKey(lat, lon, elevation_m);
    auto it = store_.find(key);
    if(it == store_.end()) {
        return std::nullopt;
    }

    auto age = std::chrono::steady_clock::now() - it->second.inserted_at;
    if(age >= ttl_) {
        store_.erase(it);
        return std::nullopt;
    }

    return it->second.forecast;
} 

// Stores or updates a forecast entry with the current timestamp under a mutex lock.
void ForecastCache::put(double lat, double lon, std::optional<double> elevation_m, const std::vector<HourlyForecast>& forecast) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::string key = makeKey(lat, lon, elevation_m);
    store_[key] = Entry{forecast, std::chrono::steady_clock::now()};
}