#pragma once

#include <filesystem>
#include <memory>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include "InvertedIndex.h"

struct SearchConflict : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct IndexStats {
    size_t documents = 0;
    double index_build_time_ms = 0;
    size_t threads_used = 0;
};

struct SearchResult {
    std::string doc_id;
    size_t score;
    std::string snippet;
};

class SearchEngine {
   public:
    explicit SearchEngine(std::filesystem::path dataset);
    IndexStats build(size_t threads);
    IndexStats stats() const;
    void require_ready() const;
    std::vector<SearchResult> search(const std::vector<std::string>& terms) const;

   private:
    std::filesystem::path dataset;
    mutable std::shared_mutex state_mutex;
    std::unique_ptr<InvertedIndex> index;
    std::vector<std::filesystem::path> documents;
    IndexStats current_stats;
    static std::string make_snippet(const std::filesystem::path& path,
                                    const std::vector<std::string>& terms);
};
