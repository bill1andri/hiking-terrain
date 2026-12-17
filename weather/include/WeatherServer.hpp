#pragma once
#include "Cache.hpp"
#include "OpenMeteoClient.hpp"
#include "RateLimiter.hpp"
#include <chrono>
#include <string>

//HTTP server exposing /api/health, /api/conditions and /api/assess.'
class WeatherServer {
    private:
        int port_;
        std::string allowed_origin_;
        OpenMeteoClient client_;
        ForecastCache cache_;
        RateLimiter limiter_;

    public:
        explicit WeatherServer(int port = 8081, const std::string& allowed_origin = "*", std::chrono::seconds cache_ttl = std::chrono::minutes(30), const std::string& open_meteo_url = "https://api.open-meteo.com");

        //Starts the blocking HTTP server loop. Returns false if binding the port fails.
        bool start(const std::string& host = "0.0.0.0");
};