#include <crow.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <sstream>
#include <unordered_map>

#include "OllamaClient.h"
#include "SearchEngine.h"
#include "ThreadPool.h"
using Json = nlohmann::json;

namespace {
std::string environment(const char* name, const char* fallback) {
    const auto* value = std::getenv(name);
    return value && *value ? value : fallback;
}

crow::response json_response(const Json& body, int status = 200) {
    crow::response response(status);
    response.set_header("Content-Type", "application/json; charset=utf-8");
    response.body = body.dump(-1, ' ', false, Json::error_handler_t::replace);
    return response;
}

crow::response error_response(const std::exception& error) {
    const int status = dynamic_cast<const SearchConflict*>(&error)          ? 409
                       : dynamic_cast<const std::invalid_argument*>(&error) ? 400
                                                                            : 500;
    return json_response({{"error", error.what()}}, status);
}

Json parse_body(const std::string& text) {
    auto body = Json::parse(text, nullptr, false);
    if (!body.is_object()) {
        throw std::invalid_argument("Expected a JSON object");
    }
    return body;
}

std::string parse_query(const Json& body) {
    if (!body.contains("query") || !body["query"].is_string()) {
        throw std::invalid_argument("query must be a string");
    }
    const auto query = body["query"].get<std::string>();
    const bool non_ascii =
        std::any_of(query.begin(), query.end(), [](unsigned char c) { return c >= 128; });
    if (query.empty() || query.size() > 4096 ||
        (InvertedIndex::tokenize(query).empty() && !non_ascii)) {
        throw std::invalid_argument("query must contain searchable terms (maximum 4096 bytes)");
    }
    return query;
}

Json results_json(const std::vector<SearchResult>& results) {
    auto output = Json::array();
    for (const auto& result : results) {
        output.push_back(
            {{"doc_id", result.doc_id}, {"score", result.score}, {"snippet", result.snippet}});
    }
    return output;
}

double elapsed(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
        .count();
}

struct SocketSession {
    std::mutex mutex;
    crow::websocket::connection* connection;
    bool busy = false;

    explicit SocketSession(crow::websocket::connection& connection) : connection(&connection) {}

    void send(const Json& message) {
        std::lock_guard lock(mutex);
        if (connection) {
            connection->send_text(message.dump(-1, ' ', false, Json::error_handler_t::replace));
        }
    }
};
}  // namespace

int main() {
    try {
        SearchEngine engine(environment("DATASET_PATH", "data"));
        OllamaClient ollama(environment("OLLAMA_HOST", "http://localhost:11434"),
                            environment("OLLAMA_MODEL", "qwen2.5:0.5b"));
        const auto worker_count = std::stoul(environment("SEARCH_THREADS", "8"));
        if (worker_count < 1 || worker_count > 256) {
            throw std::invalid_argument("SEARCH_THREADS must be between 1 and 256");
        }
        std::mutex sessions_mutex;
        std::unordered_map<crow::websocket::connection*, std::shared_ptr<SocketSession>> sessions;
        // Destroy workers before the sessions, Ollama client and engine they use.
        ThreadPool workers(worker_count);
        crow::SimpleApp app;

        CROW_ROUTE(app, "/")([]() {
            std::ifstream file(environment("WEB_ROOT", "web") + "/index.html");
            if (!file) {
                return crow::response(500, "Web UI file is unavailable");
            }
            std::ostringstream content;
            content << file.rdbuf();
            crow::response response(content.str());
            response.set_header("Content-Type", "text/html; charset=utf-8");
            return response;
        });

        CROW_ROUTE(app, "/api/health")([&]() {
            try {
                return json_response({{"status", "ok"}, {"ollama", ollama.available()}});
            } catch (...) {
                return json_response({{"status", "ok"}, {"ollama", false}});
            }
        });

        CROW_ROUTE(app, "/api/index")
            .methods(crow::HTTPMethod::Post)([&](const crow::request& req) {
                try {
                    const auto body = parse_body(req.body);
                    if (!body.contains("threads") || !body["threads"].is_number_integer() ||
                        body["threads"] < 1 || body["threads"] > 256) {
                        throw std::invalid_argument("threads must be an integer between 1 and 256");
                    }
                    const auto stats = engine.build(body["threads"].get<size_t>());
                    return json_response({{"status", "ok"},
                                          {"documents_indexed", stats.documents},
                                          {"time_ms", stats.index_build_time_ms}});
                } catch (const std::exception& error) {
                    return error_response(error);
                }
            });

        CROW_ROUTE(app, "/api/stats")([&]() {
            try {
                const auto stats = engine.stats();
                return json_response({{"documents", stats.documents},
                                      {"index_build_time_ms", stats.index_build_time_ms},
                                      {"threads_used", stats.threads_used}});
            } catch (const std::exception& error) {
                return error_response(error);
            }
        });

        CROW_ROUTE(app, "/api/search")
            .methods(crow::HTTPMethod::Post)([&](const crow::request& req) {
                try {
                    const auto body = parse_body(req.body);
                    const auto query = parse_query(body);
                    if (!body.contains("mode") || body["mode"] != "keyword") {
                        throw std::invalid_argument("mode must be keyword");
                    }
                    engine.require_ready();
                    auto task = std::make_shared<std::packaged_task<Json()>>([&, query]() {
                        const auto start = std::chrono::steady_clock::now();
                        auto terms = InvertedIndex::tokenize(query);
                        const auto expanded = ollama.expand(query);
                        terms.insert(terms.end(), expanded.begin(), expanded.end());
                        return Json{{"results", results_json(engine.search(terms))},
                                    {"time_ms", elapsed(start)}};
                    });
                    auto result = task->get_future();
                    workers.add_task([task]() { (*task)(); });
                    return json_response(result.get());
                } catch (const std::exception& error) {
                    return error_response(error);
                }
            });

        CROW_WEBSOCKET_ROUTE(app, "/ws/search")
            .onopen([&](crow::websocket::connection& connection) {
                std::lock_guard lock(sessions_mutex);
                sessions[&connection] = std::make_shared<SocketSession>(connection);
            })
            .onclose([&](crow::websocket::connection& connection, const std::string&, uint16_t) {
                std::lock_guard lock(sessions_mutex);
                const auto it = sessions.find(&connection);
                if (it != sessions.end()) {
                    const auto session = it->second;
                    std::lock_guard session_lock(session->mutex);
                    session->connection = nullptr;
                    sessions.erase(it);
                }
            })
            .onmessage([&](crow::websocket::connection& connection, const std::string& message,
                           bool binary) {
                std::shared_ptr<SocketSession> session;
                {
                    std::lock_guard lock(sessions_mutex);
                    session = sessions.at(&connection);
                }
                try {
                    if (binary) {
                        throw std::invalid_argument("Expected a text JSON message");
                    }
                    const auto query = parse_query(parse_body(message));
                    engine.require_ready();
                    {
                        std::lock_guard lock(session->mutex);
                        if (session->busy) {
                            throw SearchConflict("A search is already running on this connection");
                        }
                        session->busy = true;
                    }
                    workers.add_task([&, session, query]() {
                        try {
                            const auto expanded = ollama.expand(query);
                            session->send(
                                {{"stage", "query_expansion"},
                                 {"data", {{"original", query}, {"expanded_terms", expanded}}}});
                            auto terms = InvertedIndex::tokenize(query);
                            terms.insert(terms.end(), expanded.begin(), expanded.end());
                            const auto start = std::chrono::steady_clock::now();
                            const auto results = results_json(engine.search(terms));
                            session->send(
                                {{"stage", "keyword_search"},
                                 {"data", {{"results", results}, {"time_ms", elapsed(start)}}}});
                            session->send({{"stage", "done"}});
                        } catch (const std::exception& error) {
                            session->send(
                                {{"stage", "error"}, {"data", {{"error", error.what()}}}});
                        }
                        std::lock_guard lock(session->mutex);
                        session->busy = false;
                    });
                } catch (const std::exception& error) {
                    session->send({{"stage", "error"}, {"data", {{"error", error.what()}}}});
                }
            });

        const auto port = std::stoul(environment("PORT", "8080"));
        if (port == 0 || port > 65535) {
            throw std::invalid_argument("PORT must be between 1 and 65535");
        }
        app.port(static_cast<uint16_t>(port))
            .concurrency(static_cast<unsigned>(worker_count + 2))
            .run();
        workers.wait_all();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
