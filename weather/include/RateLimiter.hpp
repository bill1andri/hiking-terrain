#pragma once
#include <chrono>
#include <mutex>
#include <string>
#include <unordered_map>

//Thread-safe fixed-window rate limiter per client IP
class RateLimiter {
    private:
        struct Window {
            int count = 0;
            std::chrono::steady_clock::time_point window_start;
        };

        int max_requests_;
        std::chrono::seconds window_;
        std::unordered_map<std::string, Window> clients_;
        std::mutex mutex_;

    public:
        explicit RateLimiter(int max_requests = 30, std::chrono::seconds window = std::chrono::seconds(60));

        //Returns true if the client IP is within the allowed request limit.
        bool allow(const std::string& ip);
};