#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <future>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "InvertedIndex.h"
#include "SearchEngine.h"
#include "ThreadPool.h"
#include "test_harness.h"

using namespace std::chrono_literals;
using Strings = std::vector<std::string>;
using Scores = InvertedIndex::Scores;

namespace {

// Temporary corpus directory, removed when the test ends.
class TempCorpus {
   public:
    TempCorpus() {
        static std::atomic<unsigned> counter{0};
        std::random_device seed;
        path_ = std::filesystem::temp_directory_path() /
                ("unit_corpus_" + std::to_string(seed()) + "_" + std::to_string(++counter));
        std::filesystem::create_directories(path_);
    }
    ~TempCorpus() {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }
    TempCorpus(const TempCorpus&) = delete;
    TempCorpus& operator=(const TempCorpus&) = delete;

    void write(const std::string& relative, const std::string& text) const {
        const auto file = path_ / relative;
        std::filesystem::create_directories(file.parent_path());
        std::ofstream(file, std::ios::binary) << text;
    }
    std::string path() const {
        return path_.string();
    }
    std::filesystem::path root() const {
        return path_;
    }

   private:
    std::filesystem::path path_;
};

Scores pairs(std::initializer_list<std::pair<InvertedIndex::DocumentId, size_t>> values) {
    return Scores(values);
}

std::string ids(const std::vector<SearchResult>& results) {
    std::string joined;
    for (const auto& result : results) {
        joined += result.doc_id + ":" + std::to_string(result.score) + " ";
    }
    return joined;
}

}  // namespace

// ---------------------------------------------------------------- tokenize

TEST(tokenize_returns_nothing_for_empty_text_and_separators) {
    CHECK(InvertedIndex::tokenize("").empty());
    CHECK(InvertedIndex::tokenize(" \t\n,.!?-'\"()").empty());
}

TEST(tokenize_lowercases_letters_and_keeps_digits) {
    CHECK(InvertedIndex::tokenize("Hello WORLD 42abc A1") ==
          Strings({"hello", "world", "42abc", "a1"}));
}

TEST(tokenize_splits_on_punctuation_inside_words) {
    CHECK(InvertedIndex::tokenize("sea-adventure,dog's") ==
          Strings({"sea", "adventure", "dog", "s"}));
}

TEST(tokenize_keeps_word_at_end_of_text) {
    CHECK(InvertedIndex::tokenize("end") == Strings({"end"}));
    CHECK(InvertedIndex::tokenize("  two words") == Strings({"two", "words"}));
}

TEST(tokenize_treats_non_ascii_bytes_as_separators) {
    CHECK(InvertedIndex::tokenize("caf\xC3\xA9 ok") == Strings({"caf", "ok"}));
    CHECK(InvertedIndex::tokenize("\xD0\xBF\xD1\x80\xD0\xB8\xD0\xB2\xD1\x96\xD1\x82").empty());
}

TEST(tokenize_keeps_duplicates_in_order) {
    CHECK(InvertedIndex::tokenize("Fox fox FOX dog") == Strings({"fox", "fox", "fox", "dog"}));
}

// ----------------------------------------------------------- InvertedIndex

TEST(index_search_on_empty_index_returns_nothing) {
    InvertedIndex index;
    CHECK(index.search({"fox"}).empty());
    CHECK(index.search({}).empty());
}

TEST(index_empty_document_adds_no_terms) {
    InvertedIndex index;
    index.add_document(0, "");
    index.add_document(1, " ... ");
    CHECK(index.search({"", "fox"}).empty());
}

TEST(index_score_counts_distinct_matched_query_terms) {
    InvertedIndex index;
    index.add_document(0, "fox and dog");
    index.add_document(1, "dog only");
    index.add_document(2, "cat");
    CHECK(index.search({"fox", "dog"}) == pairs({{0, 2}, {1, 1}}));
}

TEST(index_repeated_words_in_document_count_once) {
    InvertedIndex index;
    index.add_document(0, "fox fox FOX Fox");
    CHECK(index.search({"fox"}) == pairs({{0, 1}}));
}

TEST(index_repeated_terms_in_query_count_once) {
    InvertedIndex index;
    index.add_document(0, "fox dog");
    CHECK(index.search({"fox", "fox", "dog", "fox"}) == pairs({{0, 2}}));
}

TEST(index_results_are_ordered_by_document_id) {
    InvertedIndex index;
    for (InvertedIndex::DocumentId id : {7u, 2u, 9u, 0u, 4u}) {
        index.add_document(id, "common");
    }
    CHECK(index.search({"common"}) == pairs({{0, 1}, {2, 1}, {4, 1}, {7, 1}, {9, 1}}));
}

TEST(index_search_expects_normalized_terms) {
    InvertedIndex index;
    index.add_document(0, "Fox");
    CHECK(index.search({"FOX"}).empty());
    CHECK(index.search({"fox"}) == pairs({{0, 1}}));
}

TEST(index_keeps_every_term_through_many_rehashes) {
    // 40 000 distinct terms: each of the 32 shard tables doubles from 16 buckets many times.
    InvertedIndex index;
    constexpr unsigned terms = 40000;
    constexpr unsigned per_document = 100;
    for (unsigned document = 0; document < terms / per_document; ++document) {
        std::string text;
        for (unsigned t = 0; t < per_document; ++t) {
            text += "t" + std::to_string(document * per_document + t) + ' ';
        }
        index.add_document(document, text);
    }
    for (unsigned term = 0; term < terms; ++term) {
        const auto found = index.search({"t" + std::to_string(term)});
        CHECK(found == pairs({{term / per_document, 1}}));
    }
}

TEST(index_matches_reference_implementation_on_random_corpus) {
    std::mt19937 random(20261212);
    std::uniform_int_distribution<int> word(0, 2999);
    std::uniform_int_distribution<int> length(0, 300);
    std::map<std::string, std::set<InvertedIndex::DocumentId>> reference;
    InvertedIndex index;
    for (InvertedIndex::DocumentId id = 0; id < 400; ++id) {
        std::string text;
        for (int i = length(random); i > 0; --i) {
            const auto term = "w" + std::to_string(word(random));
            text += term + (i % 7 == 0 ? ", " : " ");
            reference[term].insert(id);
        }
        index.add_document(id, text);
    }
    std::uniform_int_distribution<int> query_size(1, 6);
    for (int query = 0; query < 300; ++query) {
        Strings terms;
        for (int i = query_size(random); i > 0; --i) {
            terms.push_back("w" + std::to_string(word(random) + (i == 1 ? 100 : 0)));
        }
        std::map<InvertedIndex::DocumentId, size_t> expected_scores;
        for (const auto& term : std::set<std::string>(terms.begin(), terms.end())) {
            const auto it = reference.find(term);
            if (it != reference.end()) {
                for (const auto id : it->second) {
                    ++expected_scores[id];
                }
            }
        }
        const Scores expected(expected_scores.begin(), expected_scores.end());
        CHECK(index.search(terms) == expected);
    }
}

TEST(index_concurrent_writers_and_readers_lose_nothing) {
    InvertedIndex index;
    constexpr unsigned writers = 8;
    constexpr unsigned documents_per_writer = 150;
    std::atomic<bool> writing{true};
    std::atomic<bool> invalid_read{false};
    std::vector<std::thread> threads;
    for (unsigned w = 0; w < writers; ++w) {
        threads.emplace_back([&, w]() {
            for (unsigned d = 0; d < documents_per_writer; ++d) {
                const auto id = w * documents_per_writer + d;
                index.add_document(id, "shared u" + std::to_string(id) + " shared");
            }
        });
    }
    std::thread reader([&]() {
        while (writing) {
            for (const auto& [id, score] : index.search({"shared", "u0", "u1"})) {
                if (id >= writers * documents_per_writer || score > 2) {
                    invalid_read = true;
                }
            }
        }
    });
    for (auto& thread : threads) {
        thread.join();
    }
    writing = false;
    reader.join();
    CHECK(!invalid_read);
    const auto all = index.search({"shared"});
    CHECK_EQ(all.size(), size_t{writers * documents_per_writer});
    for (unsigned id = 0; id < writers * documents_per_writer; ++id) {
        CHECK(all[id] == std::make_pair(InvertedIndex::DocumentId{id}, size_t{1}));
        CHECK(index.search({"u" + std::to_string(id)}) == pairs({{id, 1}}));
    }
}

// --------------------------------------------------------------- ThreadPool

TEST(pool_rejects_zero_threads) {
    CHECK_THROWS(std::invalid_argument, ThreadPool pool(0));
}

TEST(pool_reports_thread_count) {
    ThreadPool pool(3);
    CHECK_EQ(pool.get_threads_count(), size_t{3});
}

TEST(pool_wait_all_without_tasks_returns_immediately) {
    ThreadPool pool(2);
    pool.wait_all();
    pool.wait_all();
}

TEST(pool_forwards_task_arguments) {
    ThreadPool pool(1);
    std::string received;
    pool.add_task(
        [&](int number, const std::string& text) { received = text + std::to_string(number); }, 7,
        std::string("x"));
    pool.wait_all();
    CHECK_EQ(received, std::string("x7"));
}

TEST(pool_runs_every_task_exactly_once) {
    constexpr int tasks = 10000;
    std::vector<std::atomic<int>> runs(tasks);
    {
        ThreadPool pool(4);
        for (int i = 0; i < tasks; ++i) {
            pool.add_task([&runs, i]() { ++runs[i]; });
        }
        pool.wait_all();
    }
    CHECK(std::all_of(runs.begin(), runs.end(), [](const auto& count) { return count == 1; }));
}

TEST(pool_accepts_tasks_from_many_producer_threads) {
    std::atomic<int> completed{0};
    ThreadPool pool(4);
    std::vector<std::thread> producers;
    for (int p = 0; p < 8; ++p) {
        producers.emplace_back([&]() {
            for (int i = 0; i < 1000; ++i) {
                pool.add_task([&]() { ++completed; });
            }
        });
    }
    for (auto& producer : producers) {
        producer.join();
    }
    pool.wait_all();
    CHECK_EQ(completed.load(), 8000);
}

TEST(pool_runs_tasks_in_parallel) {
    // Four tasks wait for each other: this only succeeds if four workers run at once.
    constexpr int workers = 4;
    ThreadPool pool(workers);
    std::mutex mutex;
    std::condition_variable all_arrived;
    int arrived = 0;
    std::atomic<int> met{0};
    for (int i = 0; i < workers; ++i) {
        pool.add_task([&]() {
            std::unique_lock lock(mutex);
            ++arrived;
            all_arrived.notify_all();
            if (all_arrived.wait_for(lock, 5s, [&]() { return arrived == workers; })) {
                ++met;
            }
        });
    }
    pool.wait_all();
    CHECK_EQ(met.load(), workers);
}

TEST(pool_with_one_thread_is_fifo) {
    std::vector<int> order;
    ThreadPool pool(1);
    for (int i = 0; i < 100; ++i) {
        pool.add_task([&order, i]() { order.push_back(i); });
    }
    pool.wait_all();
    for (int i = 0; i < 100; ++i) {
        CHECK_EQ(order[i], i);
    }
}

TEST(pool_rethrows_only_first_exception_once) {
    ThreadPool pool(1);
    pool.add_task([]() { throw std::runtime_error("first"); });
    pool.add_task([]() { throw std::logic_error("second"); });
    std::string message;
    try {
        pool.wait_all();
    } catch (const std::runtime_error& error) {
        message = error.what();
    }
    CHECK_EQ(message, std::string("first"));
    pool.wait_all();  // The stored exception was consumed.
}

TEST(pool_keeps_working_after_task_exception) {
    std::atomic<int> completed{0};
    ThreadPool pool(2);
    pool.add_task([]() { throw std::runtime_error("failure"); });
    CHECK_THROWS(std::runtime_error, pool.wait_all());
    for (int i = 0; i < 10; ++i) {
        pool.add_task([&]() { ++completed; });
    }
    pool.wait_all();
    CHECK_EQ(completed.load(), 10);
}

TEST(pool_pause_holds_tasks_until_resume) {
    std::atomic<int> completed{0};
    ThreadPool pool(4);
    pool.pause();
    for (int i = 0; i < 100; ++i) {
        pool.add_task([&]() { ++completed; });
    }
    std::this_thread::sleep_for(50ms);
    CHECK_EQ(completed.load(), 0);
    pool.resume();
    pool.wait_all();
    CHECK_EQ(completed.load(), 100);
}

TEST(pool_destructor_drains_queued_tasks) {
    std::atomic<int> completed{0};
    {
        ThreadPool pool(2);
        pool.pause();
        for (int i = 0; i < 50; ++i) {
            pool.add_task([&]() { ++completed; });
        }
    }
    CHECK_EQ(completed.load(), 50);
}

TEST(pool_stop_immediately_discards_queue_and_rejects_new_tasks) {
    std::atomic<int> completed{0};
    std::promise<void> release;
    auto released = release.get_future().share();
    std::promise<void> started;
    ThreadPool pool(1);
    pool.add_task([&, released]() {
        started.set_value();
        released.wait();
        ++completed;
    });
    started.get_future().wait();  // The only worker is now busy.
    for (int i = 0; i < 10; ++i) {
        pool.add_task([&]() { ++completed; });
    }
    pool.stop_immediately();
    release.set_value();
    pool.wait_all();
    CHECK_EQ(completed.load(), 1);
    CHECK_THROWS(std::runtime_error, pool.add_task([]() {}));
}

// ------------------------------------------------------------- SearchEngine

TEST(engine_reports_empty_stats_before_first_build) {
    TempCorpus corpus;
    SearchEngine engine(corpus.path());
    const auto stats = engine.stats();
    CHECK_EQ(stats.documents, size_t{0});
    CHECK_EQ(stats.threads_used, size_t{0});
    CHECK_EQ(stats.index_build_time_ms, 0.0);
}

TEST(engine_refuses_search_before_build) {
    TempCorpus corpus;
    SearchEngine engine(corpus.path());
    CHECK_THROWS(SearchConflict, engine.require_ready());
    CHECK_THROWS(SearchConflict, engine.search({"fox"}));
}

TEST(engine_rejects_thread_count_outside_1_to_256) {
    TempCorpus corpus;
    corpus.write("a.txt", "fox");
    SearchEngine engine(corpus.path());
    CHECK_THROWS(std::invalid_argument, engine.build(0));
    CHECK_THROWS(std::invalid_argument, engine.build(257));
    CHECK_EQ(engine.build(256).threads_used, size_t{256});
}

TEST(engine_fails_for_missing_directory) {
    TempCorpus corpus;
    SearchEngine engine((corpus.root() / "missing").string());
    CHECK_THROWS(std::runtime_error, engine.build(1));
}

TEST(engine_fails_when_directory_has_no_txt_files) {
    TempCorpus corpus;
    corpus.write("notes.md", "fox");
    corpus.write("data.TXT.bak", "fox");
    SearchEngine engine(corpus.path());
    CHECK_THROWS(std::runtime_error, engine.build(1));
}

TEST(engine_indexes_txt_files_recursively_and_ignores_others) {
    TempCorpus corpus;
    corpus.write("a.txt", "fox");
    corpus.write("sub/b.txt", "fox");
    corpus.write("sub/deeper/c.txt", "fox");
    corpus.write("readme.md", "fox");
    SearchEngine engine(corpus.path());
    const auto stats = engine.build(2);
    CHECK_EQ(stats.documents, size_t{3});
    CHECK_EQ(stats.threads_used, size_t{2});
    CHECK(stats.index_build_time_ms >= 0.0);
    CHECK_EQ(ids(engine.search({"fox"})), std::string("a.txt:1 sub/b.txt:1 sub/deeper/c.txt:1 "));
}

TEST(engine_indexes_empty_files) {
    TempCorpus corpus;
    corpus.write("empty.txt", "");
    corpus.write("full.txt", "fox");
    SearchEngine engine(corpus.path());
    CHECK_EQ(engine.build(1).documents, size_t{2});
    CHECK_EQ(ids(engine.search({"fox"})), std::string("full.txt:1 "));
}

TEST(engine_ranks_by_score_then_by_path) {
    TempCorpus corpus;
    corpus.write("d.txt", "fox");
    corpus.write("c.txt", "fox dog sea");
    corpus.write("b.txt", "dog");
    corpus.write("a.txt", "sea fox");
    SearchEngine engine(corpus.path());
    engine.build(2);
    CHECK_EQ(ids(engine.search({"fox", "dog", "sea"})),
             std::string("c.txt:3 a.txt:2 b.txt:1 d.txt:1 "));
    CHECK(engine.search({"missing"}).empty());
}

TEST(engine_gives_identical_results_for_any_thread_count) {
    TempCorpus corpus;
    std::mt19937 random(7);
    std::uniform_int_distribution<int> word(0, 199);
    for (int file = 0; file < 60; ++file) {
        std::string text;
        for (int i = 0; i < 80; ++i) {
            text += "w" + std::to_string(word(random)) + (i % 10 == 9 ? "\n" : " ");
        }
        corpus.write("doc" + std::to_string(file) + ".txt", text);
    }
    SearchEngine engine(corpus.path());
    const Strings query{"w1", "w17", "w42", "w99"};
    engine.build(1);
    const auto expected = engine.search(query);
    CHECK(!expected.empty());
    for (size_t threads : {2u, 3u, 4u, 8u}) {
        engine.build(threads);
        const auto actual = engine.search(query);
        CHECK_EQ(actual.size(), expected.size());
        for (size_t i = 0; i < actual.size(); ++i) {
            CHECK_EQ(actual[i].doc_id, expected[i].doc_id);
            CHECK_EQ(actual[i].score, expected[i].score);
            CHECK_EQ(actual[i].snippet, expected[i].snippet);
        }
    }
}

TEST(engine_rebuild_picks_up_new_documents) {
    TempCorpus corpus;
    corpus.write("a.txt", "fox");
    SearchEngine engine(corpus.path());
    engine.build(1);
    corpus.write("b.txt", "fox");
    CHECK_EQ(engine.build(1).documents, size_t{2});
    CHECK_EQ(engine.stats().documents, size_t{2});
    CHECK_EQ(ids(engine.search({"fox"})), std::string("a.txt:1 b.txt:1 "));
}

TEST(engine_failed_rebuild_keeps_previous_index_and_stats) {
    TempCorpus corpus;
    corpus.write("a.txt", "fox");
    SearchEngine engine(corpus.path());
    const auto before = engine.build(3);
    std::filesystem::rename(corpus.root() / "a.txt", corpus.root() / "a.bak");
    CHECK_THROWS(std::runtime_error, engine.build(1));
    const auto after = engine.stats();
    CHECK_EQ(after.documents, before.documents);
    CHECK_EQ(after.threads_used, before.threads_used);
    CHECK_EQ(after.index_build_time_ms, before.index_build_time_ms);
    engine.require_ready();  // The old complete index is still published.
}

TEST(engine_failed_rebuild_on_unreadable_file_keeps_previous_index) {
    TempCorpus corpus;
    corpus.write("a.txt", "fox");
    corpus.write("b.txt", "dog");
    SearchEngine engine(corpus.path());
    engine.build(2);
    const auto locked = corpus.root() / "b.txt";
    std::filesystem::permissions(locked, std::filesystem::perms::none);
    if (std::ifstream(locked)) {
        std::filesystem::permissions(locked, std::filesystem::perms::owner_all);
        test::skip("file permissions cannot block reading here (root or Windows)");
    }
    CHECK_THROWS(std::runtime_error, engine.build(2));
    std::filesystem::permissions(locked, std::filesystem::perms::owner_all);
    CHECK_EQ(engine.stats().documents, size_t{2});
    CHECK_EQ(ids(engine.search({"fox", "dog"})), std::string("a.txt:1 b.txt:1 "));
}

TEST(engine_search_fails_when_indexed_file_disappears) {
    TempCorpus corpus;
    corpus.write("a.txt", "fox");
    SearchEngine engine(corpus.path());
    engine.build(1);
    std::filesystem::remove(corpus.root() / "a.txt");
    CHECK_THROWS(std::runtime_error, engine.search({"fox"}));
}

TEST(engine_snippet_is_empty_when_file_changed_after_build) {
    TempCorpus corpus;
    corpus.write("a.txt", "fox");
    SearchEngine engine(corpus.path());
    engine.build(1);
    corpus.write("a.txt", "dog");
    const auto results = engine.search({"fox"});
    CHECK_EQ(results.size(), size_t{1});
    CHECK_EQ(results[0].snippet, std::string(""));
}

TEST(engine_reports_conflict_while_index_is_being_built) {
    // A large corpus keeps build() busy; a second thread polls the engine meanwhile.
    TempCorpus corpus;
    const std::string chunk = std::string(200000, 'x') + " fox\n";
    for (int file = 0; file < 150; ++file) {
        corpus.write("doc" + std::to_string(file) + ".txt", chunk);
    }
    SearchEngine engine(corpus.path());
    engine.build(2);
    bool stats_conflict = false;
    bool search_conflict = false;
    std::atomic<bool> build_conflict{false};
    for (int attempt = 0; attempt < 5 && !(stats_conflict && search_conflict && build_conflict);
         ++attempt) {
        std::atomic<bool> building{false};
        std::atomic<bool> finished{false};
        std::thread builder([&]() {
            building = true;
            try {
                engine.build(1);
            } catch (const SearchConflict&) {
                build_conflict = true;  // The polling thread happened to start first.
            }
            finished = true;
        });
        while (!building) {
            std::this_thread::yield();
        }
        while (!finished) {
            try {
                engine.stats();
            } catch (const SearchConflict&) {
                stats_conflict = true;
            }
            try {
                engine.search({"fox"});
            } catch (const SearchConflict&) {
                search_conflict = true;
            }
            try {
                engine.build(1);
            } catch (const SearchConflict&) {
                build_conflict = true;
            }
        }
        builder.join();
    }
    CHECK(stats_conflict);
    CHECK(search_conflict);
    CHECK(build_conflict);
    CHECK_EQ(engine.stats().documents, size_t{150});
    engine.require_ready();
}

// ------------------------------------------------------------ snippets

TEST(snippet_comes_from_first_line_with_a_query_term) {
    TempCorpus corpus;
    corpus.write("a.txt", "nothing here\nthe quick fox\nfox again");
    SearchEngine engine(corpus.path());
    engine.build(1);
    CHECK_EQ(engine.search({"fox"})[0].snippet, std::string("the quick fox"));
}

TEST(snippet_matches_whole_words_case_insensitively) {
    TempCorpus corpus;
    corpus.write("a.txt", "foxes run away\nThe FOX sleeps");
    SearchEngine engine(corpus.path());
    engine.build(1);
    CHECK_EQ(engine.search({"fox"})[0].snippet, std::string("The FOX sleeps"));
}

TEST(snippet_uses_any_of_the_query_terms) {
    TempCorpus corpus;
    corpus.write("a.txt", "a dog barks\nthe fox");
    SearchEngine engine(corpus.path());
    engine.build(1);
    CHECK_EQ(engine.search({"fox", "dog"})[0].snippet, std::string("a dog barks"));
}

TEST(snippet_starts_60_bytes_before_match_and_is_200_bytes_long) {
    const std::string line = std::string(100, '.') + "target" + std::string(300, '.');
    TempCorpus corpus;
    corpus.write("a.txt", line);
    SearchEngine engine(corpus.path());
    engine.build(1);
    const auto snippet = engine.search({"target"})[0].snippet;
    CHECK_EQ(snippet, line.substr(40, 200));
    CHECK_EQ(snippet.find("target"), size_t{60});
}

TEST(snippet_starts_at_line_beginning_for_early_match) {
    TempCorpus corpus;
    corpus.write("a.txt", "ab target cd");
    SearchEngine engine(corpus.path());
    engine.build(1);
    CHECK_EQ(engine.search({"target"})[0].snippet, std::string("ab target cd"));
}

int main() {
    return test::run_all();
}
