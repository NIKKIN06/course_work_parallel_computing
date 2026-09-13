#include "SearchEngine.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iterator>
#include <limits>
#include <mutex>

#include "ThreadPool.h"

namespace {
std::string read_document(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) {
        throw std::runtime_error("Cannot read document: " + path.string());
    }
    const auto length = input.tellg();
    if (length < 0) {
        throw std::runtime_error("Cannot determine document size: " + path.string());
    }
    std::string text(static_cast<size_t>(length), '\0');
    input.seekg(0);
    if (!input.read(text.data(), static_cast<std::streamsize>(text.size()))) {
        throw std::runtime_error("Failed to read document: " + path.string());
    }
    return text;
}
}  // namespace

SearchEngine::SearchEngine(std::filesystem::path dataset) : dataset(std::move(dataset)) {}

IndexStats SearchEngine::build(size_t threads) {
    if (threads == 0 || threads > 256) {
        throw std::invalid_argument("threads must be between 1 and 256");
    }
    std::unique_lock lock(state_mutex, std::try_to_lock);
    if (!lock.owns_lock()) {
        throw SearchConflict("Index is busy; retry after the current operation");
    }
    const auto start = std::chrono::steady_clock::now();
    std::vector<std::filesystem::path> files;
    if (!std::filesystem::is_directory(dataset)) {
        throw std::runtime_error("Dataset directory is unavailable: " + dataset.string());
    }
    for (const auto& entry : std::filesystem::recursive_directory_iterator(dataset)) {
        if (entry.is_regular_file() && entry.path().extension() == ".txt") {
            files.push_back(entry.path());
        }
    }
    std::sort(files.begin(), files.end());
    if (files.empty()) {
        throw std::runtime_error("Dataset contains no .txt files");
    }
    if (files.size() > std::numeric_limits<InvertedIndex::DocumentId>::max()) {
        throw std::runtime_error("Dataset contains too many documents");
    }
    auto next_index = std::make_unique<InvertedIndex>();
    ThreadPool pool(threads);
    for (size_t i = 0; i < files.size(); ++i) {
        pool.add_task([&, i]() {
            next_index->add_document(static_cast<InvertedIndex::DocumentId>(i),
                                     read_document(files[i]));
        });
    }
    pool.wait_all();
    // Only publish a complete index. Failed rebuilds preserve the previous state.
    index = std::move(next_index);
    documents = std::move(files);
    current_stats = {
        documents.size(),
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count(),
        threads};
    return current_stats;
}

IndexStats SearchEngine::stats() const {
    std::shared_lock lock(state_mutex, std::try_to_lock);
    if (!lock.owns_lock()) {
        throw SearchConflict("Index is being built");
    }
    return current_stats;
}

void SearchEngine::require_ready() const {
    std::shared_lock lock(state_mutex, std::try_to_lock);
    if (!lock.owns_lock() || !index) {
        throw SearchConflict("Index is not ready; build it before searching");
    }
}

std::vector<SearchResult> SearchEngine::search(const std::vector<std::string>& terms) const {
    std::shared_lock lock(state_mutex, std::try_to_lock);
    if (!lock.owns_lock() || !index) {
        throw SearchConflict("Index is not ready; build it before searching");
    }
    const auto scores = index->search(terms);
    std::vector<std::pair<InvertedIndex::DocumentId, size_t>> ranked(scores.begin(), scores.end());
    std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
        return a.second != b.second ? a.second > b.second : a.first < b.first;
    });
    std::vector<SearchResult> results;
    results.reserve(ranked.size());
    for (const auto& [id, score] : ranked) {
        results.push_back({documents[id].lexically_relative(dataset).generic_string(), score,
                           make_snippet(documents[id], terms)});
    }
    return results;
}

std::string SearchEngine::make_snippet(const std::filesystem::path& path,
                                       const std::vector<std::string>& terms) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        throw std::runtime_error("Cannot read snippet: " + path.string());
    }
    std::string line;
    while (std::getline(input, line)) {
        std::string word;
        size_t word_start = 0;
        for (size_t i = 0; i <= line.size(); ++i) {
            const unsigned char c = i < line.size() ? line[i] : 0;
            const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
            if (letter || (c >= '0' && c <= '9')) {
                if (word.empty()) {
                    word_start = i;
                }
                word += static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
            } else if (!word.empty()) {
                if (std::find(terms.begin(), terms.end(), word) != terms.end()) {
                    const auto start = word_start > 60 ? word_start - 60 : 0;
                    return line.substr(start, 200);
                }
                word.clear();
            }
        }
    }
    return "";
}
