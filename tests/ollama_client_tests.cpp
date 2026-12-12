#include <future>
#include <string>
#include <vector>

#include "OllamaClient.h"
#include "test_harness.h"

// Only failure paths can be unit-tested without a server: success paths need a real or mock
// Ollama and are covered by the contract checks in tools/check_api.py.
namespace {
// Port 9 (discard) is closed on a normal machine, so connections are refused at once.
const std::string unreachable = "http://127.0.0.1:9";
}  // namespace

TEST(available_is_false_when_ollama_is_unreachable) {
    const OllamaClient client(unreachable, "qwen2.5:0.5b");
    CHECK(!client.available());
}

TEST(available_is_false_for_malformed_host) {
    const OllamaClient client("not a url", "qwen2.5:0.5b");
    CHECK(!client.available());
}

TEST(expand_falls_back_to_empty_list_when_ollama_is_unreachable) {
    OllamaClient client(unreachable, "qwen2.5:0.5b");
    CHECK(client.expand("sea adventure").empty());
}

TEST(expand_serves_concurrent_callers_without_losing_requests) {
    OllamaClient client(unreachable, "qwen2.5:0.5b");
    std::vector<std::future<std::vector<std::string>>> calls;
    for (int i = 0; i < 8; ++i) {
        calls.push_back(std::async(std::launch::async, [&client, i]() {
            return client.expand("query " + std::to_string(i));
        }));
    }
    for (auto& call : calls) {
        CHECK(call.get().empty());
    }
}

int main() {
    return test::run_all();
}
