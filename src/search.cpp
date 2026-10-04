#include <cpr/cpr.h>

#include <cstdlib>
#include <iostream>
#include <nlohmann/json.hpp>
#include <string>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "Usage: search \"query\"\nSet SEARCH_URL to override http://localhost:8080\n";
        return 2;
    }
    try {
        const auto* configured = std::getenv("SEARCH_URL");
        const std::string host = configured ? configured : "http://localhost:8080";
        const nlohmann::json request = {{"query", argv[1]}, {"mode", "keyword"}};
        const auto response = cpr::Post(
            cpr::Url{host + "/api/search"}, cpr::Header{{"Content-Type", "application/json"}},
            cpr::Body{request.dump()}, cpr::ConnectTimeout{2000}, cpr::Timeout{600000});
        if (response.status_code != 200) {
            std::cerr << "Search failed (HTTP " << response.status_code << "): " << response.text
                      << '\n';
            return 1;
        }
        const auto body = nlohmann::json::parse(response.text);
        for (const auto& result : body.at("results")) {
            std::cout << result.at("doc_id").get<std::string>() << "  score=" << result.at("score")
                      << '\n'
                      << result.at("snippet").get<std::string>() << "\n\n";
        }
        std::cout << "Results: " << body.at("results").size() << "; time: " << body.at("time_ms")
                  << " ms\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
