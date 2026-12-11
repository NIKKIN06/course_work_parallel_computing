#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class InvertedIndex {
   public:
    using DocumentId = std::uint32_t;
    using Scores = std::vector<std::pair<DocumentId, size_t>>;

    static std::vector<std::string> tokenize(std::string_view text);
    void add_document(DocumentId id, std::string_view text);
    Scores search(const std::vector<std::string>& terms) const;

   private:
    static std::uint64_t hash(std::string_view term);
    class TermTable {
       public:
        TermTable();
        TermTable(const TermTable&) = delete;
        TermTable& operator=(const TermTable&) = delete;

        std::vector<DocumentId>& get_or_insert(std::string_view term, std::uint64_t hash);
        const std::vector<DocumentId>* find(std::string_view term, std::uint64_t hash) const;

       private:
        struct Node {
            std::string term;
            std::uint64_t hash;
            std::vector<DocumentId> postings;
            std::unique_ptr<Node> next;
        };
        static constexpr size_t initial_capacity = 16;  // always a power of two

        size_t bucket_of(std::uint64_t hash) const;
        void rehash();

        std::vector<std::unique_ptr<Node>> buckets;
        size_t size = 0;
    };

    struct Shard {
        mutable std::shared_mutex mutex;
        TermTable terms;
    };
    static constexpr size_t shard_bits = 5;
    static constexpr size_t shard_count = size_t{1} << shard_bits;  // 32
    std::array<Shard, shard_count> shards;
};
