#include "httplib.h"
#include "json.hpp"
#include <exception>   // std::exception_ptr, std::rethrow_exception
#include <iostream>
#include <stdexcept>   // std::runtime_error
#include "DemLoader.hpp"
#include <cstdlib>
#include <string>
#include <cmath>
#include <cstdint>
#include "Crop.hpp"
#include "Gradient.hpp"
#include "GeoUtils.hpp"
#include "Export.hpp"
#include "Difficulty.hpp"

using json = nlohmann::json;

// Μέγιστο μέγεθος παραθύρου για το /api/slopes, σε μοίρες ανά πλευρά (~11 km).
// Χωρίς όριο, ένα αίτημα για όλο το tile (3601x3601) θέλει ~460 MB και ~4 s,
// και λίγα ταυτόχρονα τέτοια αιτήματα ρίχνουν τον server (Denial of Service).
constexpr double kMaxWindowDeg = 0.1;

// Τιμή που βάζει το SRTM όταν δεν υπάρχει μέτρηση (void).
constexpr std::int16_t kVoid = -32768;


static DemTile loadTileOrExit(const std::string& path) {
    try{
        return loadHgt(path, 37.0, 23.0);
    }catch (const std::exception& e){
        std::cerr<<"cannot load DEM tile: "<<e.what()<<'\n';
        std::exit(1);
    }
}

static double toDouble(const std::string& name, const std::string& text){
    std::size_t pos = 0;
    double v= 0.0;
    try{
        v = std::stod(text,&pos);
    }catch (const std::exception&){
        throw std::invalid_argument(name + " is not a number: '" + text + "'");
    }

    if(pos != text.size()){
        throw std::invalid_argument(name + " is not a number: '" + text + "'"); 
    }
    if (!std::isfinite(v)) {
        // "nan", "inf"
        throw std::invalid_argument(name + " must be a finite number, got '" + text + "'");
    }
    return v;
}

static double requiredDouble(const httplib::Request& req, const std::string& name){
    if(!req.has_param(name)){
        throw std::invalid_argument("missing parameter: "+name);
    }
    return toDouble(name,req.get_param_value(name));
}

static int optionalLimit(const httplib::Request& req){
    if(!req.has_param("limit")){
        return 20;
    }
    std::string text = req.get_param_value("limit");
    double v = toDouble("limit",text);
    if(v!=std::floor(v) || v < 1){
        throw std::invalid_argument("limit must be a whole number >= 1, got '" + text + "'");
    }
    if(v > 100) return 100;
    return static_cast<int>(v);
}

static void sendError( httplib::Response& res,int status,const std::string& message){
    json err;
    res.status = status;
    err["error"] = message;
    res.set_content(err.dump(),"application/json");
}
int main() {
    DemTile tile = loadTileOrExit("data/dem/N37E023.hgt");
    std::cout<<"Loaded tile N37E023 ("<<tile.size()<<"x"<<tile.size()<<")"<<std::endl;
    const DemTile& dem = tile;
    httplib::Server srv;

    // --- Routes ---
    srv.Get("/api/health", [](const httplib::Request&, httplib::Response& res) {
        json body;
        body["status"] = "ok";
        res.set_content(body.dump(), "application/json");
    });
    srv.Get("/api/slopes",[&dem](const httplib::Request& req, httplib::Response& res){
        try{
            double minLat=requiredDouble(req,"minLat");
            double maxLat=requiredDouble(req,"maxLat");
            double minLon=requiredDouble(req,"minLon");
            double maxLon=requiredDouble(req,"maxLon");
            int limit = optionalLimit(req);
            // +1e-9: ώστε π.χ. 38.00 - 37.90 = 0.10000000000000142 (σφάλμα double) να περνάει
            if (maxLat - minLat > kMaxWindowDeg + 1e-9 || maxLon - minLon > kMaxWindowDeg + 1e-9) {
                throw std::invalid_argument("window too large: max " +
                                            std::to_string(kMaxWindowDeg) +
                                            " degrees per side");
            }
            Grid heights = cropToGrid(dem, minLat, maxLat, minLon, maxLon);
            Grid slopes = slopeGrid(heights);
            TileIndex nw = latLonToIndex(dem, maxLat, minLon);
            std::vector<SlopePoint> points = topSteepest(heights, slopes, dem, nw, limit, 100.0);
            json body;
            body["count"] = points.size();
            body["points"] = json::array();
            body["window"]["minLat"] = minLat;
            body["window"]["maxLat"] = maxLat;
            body["window"]["minLon"] = minLon;
            body["window"]["maxLon"] = maxLon;
            for(const SlopePoint& p: points){
                json one;
                one["lat"] = p.lat;
                one["lon"] = p.lon;
                one["elevation_m"] = p.elevation;
                one["slope_deg"] = p.slope;
                one["difficulty"]  = toString(classify(p.slope));
                body["points"].push_back(one);
            }
            res.set_content(body.dump(), "application/json");
        }catch(const std::out_of_range& e){
            sendError(res,404,e.what());
        }catch(const std::invalid_argument& e){
             sendError(res,400,e.what());
        }
    });


    srv.Get("/api/elevation",[&dem](const httplib::Request& req, httplib::Response& res){
        try{
            double lat = requiredDouble(req,"lat");
            double lon = requiredDouble(req,"lon");
            TileIndex idx = latLonToIndex(dem, lat, lon);
            std::int16_t h = dem.at(idx.r, idx.c);
            if(h == kVoid){
                sendError(res, 404, "no elevation data at this point");
                return;
            }
            json body;
            body["lat"] = lat;
            body["lon"] = lon;
            body["elevation_m"] = h;
            res.set_content(body.dump(), "application/json");
        }catch(const std::out_of_range& e){
            sendError(res, 404, e.what());
        }catch(const std::invalid_argument& e){
            sendError(res, 400, e.what());
        }
    });
  
    // --- Δίχτυ 1: κάθε λάθος χωρίς body (π.χ. 404) -> JSON ---
    srv.set_error_handler([](const httplib::Request& req, httplib::Response& res) {
        if (res.body.empty()) {
            json err;
            err["error"] = httplib::status_message(res.status);
            err["path"] = req.path;
            res.set_content(err.dump(), "application/json");
        }
    });

    // --- Δίχτυ 2: exception που δεν έπιασε κανείς -> 500, χωρίς λεπτομέρειες στον client ---
    srv.set_exception_handler([](const httplib::Request&, httplib::Response& res,
                                 std::exception_ptr ep) {
        try {
            std::rethrow_exception(ep);
        } catch (const std::exception& e) {
            std::cerr << "unhandled exception: " << e.what() << std::endl;   // μόνο για σένα
        } catch (...) {
            std::cerr << "unhandled unknown exception" << std::endl;
        }
        res.status = 500;
        json err;
        err["error"] = "internal server error";                             // μόνο αυτό στον client
        res.set_content(err.dump(), "application/json");
    });


    srv.set_pre_routing_handler([](const httplib::Request&, httplib::Response& res){
        res.set_header("Access-Control-Allow-Origin","http://localhost:5500");
        return httplib::Server::HandlerResponse::Unhandled;
    });
    // --- Εκκίνηση ---
    std::cout << "Listening on http://127.0.0.1:8080" << std::endl;
    if (!srv.listen("127.0.0.1", 8080)) {
        std::cerr << "cannot listen on 127.0.0.1:8080 (port already in use?)" << std::endl;
        return 1;
    }
    return 0;
}