// Phase 3 entry point: starts the Weather & Safety HTTP server on port 8081.
#include "WeatherServer.hpp"
#include <iostream>

int main() {
    std::cout << "Note: Verdicts are an advisory aid, not a guarantee of safety.\n";
    std::cout << "Weather data by Open-Meteo.com (CC BY 4.0)\n";

    WeatherServer server(8081);
    if(!server.start("0.0.0.0")) {
        std::cerr << "Error: failed to start WeatherServer on port 8081\n";
        return 1;
    }

    return 0;
}