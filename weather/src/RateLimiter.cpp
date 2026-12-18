#include "RateLimiter.hpp"
#include <stdexcept>

//Initializes the limiter with positive max_requests and window duration
RateLimiter::RateLimiter(int max_requests, std::chrono::seconds window) 
        : max_requests_(max_requests), window_(window) 
{
    if(max_requests_ <= 0 || window_.count() <= 0) {
        throw std::invalid_argument("RateLimiter must be positive");
    }
}

//Checks and updates the request counter for the given IP under a mutex lock
bool RateLimiter::allow(const std::string& ip) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto now = std::chrono::steady_clock::now();

    auto it = clients_.find(ip);
    
    //First request from this IP, or the previous time window has expired: start fresh.
    if(it == clients_.end() || (now - it->second.window_start) >= window_) {
        clients_[ip] = Window{1, now};
        return true;
    }

    //Reject if the IP already reached the maximum requests in the current window.
    if(it->second.count >= max_requests_) {
        return false;
    }

    it->second.count++;
    return true;
}