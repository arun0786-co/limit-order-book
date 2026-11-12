// Open-addressing hash map from order id to a 32-bit slot, linear probing, backward-shift
// deletion (no tombstones). Much faster than std::unordered_map for this use: one flat
// array, no allocation per entry.
#pragma once

#include <cstdint>
#include <vector>

namespace lob {

class IdMap {
    static constexpr std::uint32_t kEmpty = UINT32_MAX;
    struct Entry {
        std::uint64_t key;
        std::uint32_t value = kEmpty;
    };
    std::vector<Entry> table_;
    std::size_t mask_;
    std::size_t size_ = 0;

    static std::size_t hash(std::uint64_t x) {   // the finaliser of splitmix64
        x ^= x >> 30; x *= 0xbf58476d1ce4e5b9ULL;
        x ^= x >> 27; x *= 0x94d049bb133111ebULL;
        return x ^ (x >> 31);
    }

    void grow() {
        std::vector<Entry> old;
        old.swap(table_);
        table_.assign(old.size() * 2, Entry{});
        mask_ = table_.size() - 1;
        size_ = 0;
        for (const Entry& e : old)
            if (e.value != kEmpty) insert(e.key, e.value);
    }

  public:
    static constexpr std::uint32_t npos = kEmpty;

    explicit IdMap(std::size_t capacity = 1 << 16) {
        std::size_t n = 16;
        while (n < capacity * 2) n <<= 1;
        table_.assign(n, Entry{});
        mask_ = n - 1;
    }

    std::uint32_t find(std::uint64_t key) const {
        for (std::size_t i = hash(key) & mask_;; i = (i + 1) & mask_) {
            const Entry& e = table_[i];
            if (e.value == kEmpty) return npos;
            if (e.key == key) return e.value;
        }
    }

    void insert(std::uint64_t key, std::uint32_t value) {   // the key must not be present
        if ((size_ + 1) * 2 > table_.size()) grow();
        std::size_t i = hash(key) & mask_;
        while (table_[i].value != kEmpty) i = (i + 1) & mask_;
        table_[i] = {key, value};
        ++size_;
    }

    bool erase(std::uint64_t key) {
        std::size_t i = hash(key) & mask_;
        while (true) {
            if (table_[i].value == kEmpty) return false;
            if (table_[i].key == key) break;
            i = (i + 1) & mask_;
        }
        // shift later entries of the same probe run back so lookups never hit a hole
        std::size_t j = i;
        while (true) {
            j = (j + 1) & mask_;
            if (table_[j].value == kEmpty) break;
            std::size_t home = hash(table_[j].key) & mask_;
            if (((j - home) & mask_) >= ((j - i) & mask_)) {
                table_[i] = table_[j];
                i = j;
            }
        }
        table_[i].value = kEmpty;
        --size_;
        return true;
    }

    std::size_t size() const { return size_; }
};

}  // namespace lob
