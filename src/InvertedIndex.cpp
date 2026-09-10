#include "InvertedIndex.h"

#include <mutex>
#include <unordered_set>

std::vector<std::string> InvertedIndex::tokenize(std::string_view text) {
    std::vector<std::string> tokens;
    std::string word;
    for (unsigned char c : text) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            word += static_cast<char>(c);
        } else if (c >= 'A' && c <= 'Z') {
            word += static_cast<char>(c - 'A' + 'a');
        } else if (!word.empty()) {
            tokens.push_back(std::move(word));
            word.clear();
        }
    }
    if (!word.empty()) {
        tokens.push_back(std::move(word));
    }
    return tokens;
}

void InvertedIndex::add_document(DocumentId id, std::string_view text) {
    const auto tokens = tokenize(text);
    const std::unordered_set<std::string> unique(tokens.begin(), tokens.end());
    std::array<std::vector<const std::string*>, shard_count> grouped;
    for (const auto& term : unique) {
        grouped[std::hash<std::string>{}(term) % shard_count].push_back(&term);
    }
    for (size_t i = 0; i < shard_count; ++i) {
        if (grouped[i].empty()) {
            continue;
        }
        std::unique_lock lock(shards[i].mutex);
        for (const auto* term : grouped[i]) {
            shards[i].postings[*term].push_back(id);
        }
    }
}

InvertedIndex::Scores InvertedIndex::search(const std::vector<std::string>& terms) const {
    Scores scores;
    const std::unordered_set<std::string> unique(terms.begin(), terms.end());
    for (const auto& term : unique) {
        const auto& shard = shards[std::hash<std::string>{}(term) % shard_count];
        std::shared_lock lock(shard.mutex);
        const auto it = shard.postings.find(term);
        if (it != shard.postings.end()) {
            for (const auto id : it->second) {
                ++scores[id];
            }
        }
    }
    return scores;
}
