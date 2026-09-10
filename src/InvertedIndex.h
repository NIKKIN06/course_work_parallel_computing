#pragma once

#include <array>
#include <cstdint>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

class InvertedIndex {
   public:
    using DocumentId = std::uint32_t;
    using Scores = std::unordered_map<DocumentId, size_t>;

    static std::vector<std::string> tokenize(std::string_view text);
    void add_document(DocumentId id, std::string_view text);
    Scores search(const std::vector<std::string>& terms) const;

   private:
    // Independent maps protect rehashing and writes with the same shard lock.
    struct Shard {
        mutable std::shared_mutex mutex;
        std::unordered_map<std::string, std::vector<DocumentId>> postings;
    };
    static constexpr size_t shard_count = 32;
    std::array<Shard, shard_count> shards;
};
