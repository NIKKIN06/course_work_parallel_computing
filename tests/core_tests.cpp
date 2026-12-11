#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string>

#include "InvertedIndex.h"
#include "SearchEngine.h"
#include "ThreadPool.h"

using namespace std::chrono_literals;

void check(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template <class Exception, class Function>
void expect_throw(Function function, const char* message) {
    try {
        function();
    } catch (const Exception&) {
        return;
    }
    throw std::runtime_error(message);
}

void test_pool() {
    expect_throw<std::invalid_argument>([]() { ThreadPool pool(0); }, "Zero workers accepted");
    std::atomic<int> completed{0};
    {
        ThreadPool pool(4);
        pool.pause();
        for (int i = 0; i < 1000; ++i) {
            pool.add_task([&]() { ++completed; });
        }
        check(completed == 0, "Paused pool executed queued work");
        pool.resume();
        pool.wait_all();
        check(completed == 1000, "Tasks were lost or duplicated");
        pool.add_task([]() { throw std::runtime_error("task failure"); });
        pool.add_task([&]() { ++completed; });
        expect_throw<std::runtime_error>([&]() { pool.wait_all(); }, "Task exception lost");
        check(completed == 1001, "Exception prevented later work");
        pool.add_task([&]() { ++completed; });
        pool.wait_all();
    }
    check(completed == 1002, "Pool cannot be reused after task failure");
    {
        ThreadPool pool(1);
        pool.pause();
        pool.add_task([&]() { ++completed; });
        // Graceful destruction must drain queued work even when paused.
    }
    check(completed == 1003, "Destructor discarded queued work");
    {
        ThreadPool pool(1);
        pool.pause();
        pool.add_task([&]() { ++completed; });
        auto waiter = std::async(std::launch::async, [&]() { pool.wait_all(); });
        check(waiter.wait_for(50ms) == std::future_status::timeout, "wait_all returned too early");
        pool.stop_immediately();
        check(waiter.wait_for(1s) == std::future_status::ready,
              "Stopped queue did not wake wait_all");
        waiter.get();
        expect_throw<std::runtime_error>([&]() { pool.add_task([]() {}); },
                                         "Stopped pool accepted work");
    }
    check(completed == 1003, "Cancelled queued work was executed");
}

void test_concurrent_index() {
    check(InvertedIndex::tokenize("FOX, dog! sea-adventure 123") ==
              std::vector<std::string>({"fox", "dog", "sea", "adventure", "123"}),
          "Token normalization differs");
    InvertedIndex index;
    ThreadPool pool(8);
    for (unsigned i = 0; i < 500; ++i) {
        pool.add_task([&, i]() {
            index.add_document(i, "Fox fox DOG");
            const auto partial = index.search({"fox", "dog", "fox"});
            for (const auto& [id, score] : partial) {
                check(id < 500 && score <= 2, "Invalid concurrent postings");
            }
        });
    }
    pool.wait_all();
    const auto scores = index.search({"fox", "dog", "fox"});
    check(scores.size() == 500, "Concurrent insert lost a document");
    for (unsigned i = 0; i < 500; ++i) {
        check(scores[i].first == i && scores[i].second == 2, "Duplicate words affected score");
    }
    check(index.search({"missing"}).empty(), "Unknown term matched documents");
}

void test_table_growth() {
    // Thousands of distinct terms force repeated rehashing inside every shard
    // while other threads insert and read concurrently.
    InvertedIndex index;
    constexpr unsigned documents = 200;
    constexpr unsigned terms_per_document = 50;
    {
        ThreadPool pool(8);
        for (unsigned d = 0; d < documents; ++d) {
            pool.add_task([&, d]() {
                std::string text;
                for (unsigned t = 0; t < terms_per_document; ++t) {
                    text += "w" + std::to_string(d * terms_per_document + t) + " shared ";
                }
                index.add_document(d, text);
                index.search({"shared", "w0"});
            });
        }
        pool.wait_all();
    }
    for (unsigned term = 0; term < documents * terms_per_document; ++term) {
        const auto found = index.search({"w" + std::to_string(term)});
        check(found.size() == 1 && found[0].first == term / terms_per_document,
              "Term lost during rehash");
    }
    check(index.search({"shared"}).size() == documents, "Shared term lost postings");
}

void test_engine(const std::string& dataset) {
    SearchEngine engine(dataset);
    check(engine.stats().documents == 0, "Unexpected initial stats");
    expect_throw<SearchConflict>([&]() { engine.search({"fox"}); }, "Search before build accepted");
    expect_throw<std::invalid_argument>([&]() { engine.build(0); },
                                        "Invalid thread count accepted");
    check(engine.build(1).documents == 3, "Wrong document count");
    const auto one = engine.search({"dog", "fox", "dog"});
    check(one.size() == 2, "OR search returned wrong documents");
    check(one[0].doc_id == "a.txt" && one[0].score == 2, "Wrong first result");
    check(one[1].doc_id == "b.txt" && one[1].score == 1, "Wrong second result");
    check(one[0].snippet.find("fox") != std::string::npos, "Snippet has no matching term");
    check(engine.search({"zzzzmissingterm"}).empty(), "Absent term matched");
    const auto stats = engine.build(4);
    check(stats.threads_used == 4 && stats.documents == 3, "Incorrect rebuild stats");
    const auto many = engine.search({"dog", "fox"});
    check(one.size() == many.size(), "Parallel build changed result count");
    for (size_t i = 0; i < one.size(); ++i) {
        check(one[i].doc_id == many[i].doc_id && one[i].score == many[i].score &&
                  one[i].snippet == many[i].snippet,
              "Parallel build changed search results");
    }
    SearchEngine missing(dataset + "/nonexistent");
    expect_throw<std::runtime_error>([&]() { missing.build(1); }, "Missing corpus accepted");
}

int main(int argc, char** argv) {
    try {
        check(argc == 2, "Expected fixture directory");
        test_pool();
        test_concurrent_index();
        test_table_growth();
        test_engine(argv[1]);
        std::cout << "PASS: pool lifecycle, exception propagation, concurrent index, rehash, "
                     "search, rebuild\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
