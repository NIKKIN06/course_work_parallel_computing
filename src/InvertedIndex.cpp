#include "InvertedIndex.h"

#include <algorithm>
#include <mutex>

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

std::uint64_t InvertedIndex::hash(std::string_view term) {
    std::uint64_t value = 14695981039346656037ULL;
    for (unsigned char c : term) {
        value ^= c;
        value *= 1099511628211ULL;
    }
    return value;
}

InvertedIndex::TermTable::TermTable() : buckets(initial_capacity) {}

size_t InvertedIndex::TermTable::bucket_of(std::uint64_t hash) const {
    return static_cast<size_t>(hash >> shard_bits) & (buckets.size() - 1);
}

void InvertedIndex::TermTable::rehash() {
    std::vector<std::unique_ptr<Node>> old(buckets.size() * 2);
    old.swap(buckets);
    for (auto& head : old) {
        while (head) {
            auto node = std::move(head);
            head = std::move(node->next);
            auto& slot = buckets[bucket_of(node->hash)];
            node->next = std::move(slot);
            slot = std::move(node);
        }
    }
}

std::vector<InvertedIndex::DocumentId>& InvertedIndex::TermTable::get_or_insert(
    std::string_view term, std::uint64_t hash) {
    for (Node* node = buckets[bucket_of(hash)].get(); node; node = node->next.get()) {
        if (node->hash == hash && node->term == term) {
            return node->postings;
        }
    }
    if ((size + 1) * 4 > buckets.size() * 3) {  // load factor > 0.75
        rehash();
    }
    auto node = std::make_unique<Node>();
    node->term = std::string(term);
    node->hash = hash;
    auto& slot = buckets[bucket_of(hash)];
    node->next = std::move(slot);
    slot = std::move(node);
    ++size;
    return slot->postings;
}

const std::vector<InvertedIndex::DocumentId>* InvertedIndex::TermTable::find(
    std::string_view term, std::uint64_t hash) const {
    for (const Node* node = buckets[bucket_of(hash)].get(); node; node = node->next.get()) {
        if (node->hash == hash && node->term == term) {
            return &node->postings;
        }
    }
    return nullptr;
}

void InvertedIndex::add_document(DocumentId id, std::string_view text) {
    auto tokens = tokenize(text);
    std::sort(tokens.begin(), tokens.end());
    tokens.erase(std::unique(tokens.begin(), tokens.end()), tokens.end());
    std::array<std::vector<std::pair<const std::string*, std::uint64_t>>, shard_count> grouped;
    for (const auto& term : tokens) {
        const auto h = hash(term);
        grouped[h % shard_count].emplace_back(&term, h);
    }
    for (size_t i = 0; i < shard_count; ++i) {
        if (grouped[i].empty()) {
            continue;
        }
        std::unique_lock lock(shards[i].mutex);
        for (const auto& [term, h] : grouped[i]) {
            shards[i].terms.get_or_insert(*term, h).push_back(id);
        }
    }
}

InvertedIndex::Scores InvertedIndex::search(const std::vector<std::string>& terms) const {
    std::vector<std::string> unique(terms);
    std::sort(unique.begin(), unique.end());
    unique.erase(std::unique(unique.begin(), unique.end()), unique.end());

    std::vector<DocumentId> hits;
    for (const auto& term : unique) {
        const auto h = hash(term);
        const auto& shard = shards[h % shard_count];
        std::shared_lock lock(shard.mutex);
        if (const auto* postings = shard.terms.find(term, h)) {
            hits.insert(hits.end(), postings->begin(), postings->end());
        }
    }

    // Score = number of distinct query terms in the document = run length after sorting.
    std::sort(hits.begin(), hits.end());
    Scores scores;
    for (size_t i = 0; i < hits.size();) {
        size_t j = i;
        while (j < hits.size() && hits[j] == hits[i]) {
            ++j;
        }
        scores.emplace_back(hits[i], j - i);
        i = j;
    }
    return scores;
}
