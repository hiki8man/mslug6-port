#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "dream/runtime/checkpoint.h"

namespace dream::state {

// A transient representation of an immutable checkpoint. The flat image stays
// the only format accepted by the machine, disk writer and restore callbacks.
class PagedImage {
public:
    static constexpr std::size_t page_size = 16384;

    explicit PagedImage(const Checkpoint::Buffer& bytes, const PagedImage* previous = nullptr)
        : size_(bytes.size()) {
        pages_.reserve(size_ / page_size + (size_ % page_size != 0));
        for (std::size_t off = 0; off < size_;) {
            const auto* p = bytes.data() + off;
            const auto n = std::min(page_size, size_ - off);
            const auto i = pages_.size();
            if (previous && i < previous->pages_.size() && previous->pages_[i]->size() == n &&
                !std::memcmp(p, previous->pages_[i]->data(), n))
                pages_.push_back(previous->pages_[i]);
            else
                pages_.push_back(std::make_shared<Checkpoint::Buffer>(p, p + n));
            off += n;
        }
    }

    std::span<const Checkpoint::Image> pages() const { return pages_; }

    Checkpoint::Image image() const {
        auto data = std::make_shared<Checkpoint::Buffer>();
        data->reserve(size_);
        for (const auto& p : pages_) data->insert(data->end(), p->begin(), p->end());
        return data;
    }

    std::size_t unique_bytes_since(const PagedImage* previous) const {
        std::size_t n = 0;
        for (std::size_t i = 0; i < pages_.size(); ++i)
            if (!previous || i >= previous->pages_.size() || pages_[i] != previous->pages_[i])
                n += pages_[i]->size();
        return n;
    }

    struct WordEdit {
        std::size_t offset;
        std::uint16_t expected, replacement;
    };

    // Validate every field against the captured layout before copying pages.
    // The caller supplies sorted, disjoint native u16 fields within pages.
    template <std::size_t N>
    bool replace_words(const std::array<WordEdit, N>& edits) {
        constexpr auto width = sizeof(std::uint16_t);
        std::size_t end = 0;
        for (const auto& e : edits) {
            if (e.offset < end || e.offset >= size_ || size_ - e.offset < width ||
                e.offset % page_size > page_size - width)
                return false;
            const auto& page = *pages_[e.offset / page_size];
            if (std::memcmp(page.data() + e.offset % page_size, &e.expected, width))
                return false;
            end = e.offset + width;
        }

        // Publish only once all changed pages have been allocated successfully.
        std::array<std::pair<std::size_t, std::shared_ptr<Checkpoint::Buffer>>, N> changed;
        std::size_t count = 0;
        for (const auto& e : edits) {
            if (e.expected == e.replacement)
                continue;
            const auto i = e.offset / page_size;
            if (!count || changed[count - 1].first != i)
                changed[count++] = {i, std::make_shared<Checkpoint::Buffer>(*pages_[i])};
            auto* p = changed[count - 1].second->data() + e.offset % page_size;
            std::memcpy(p, &e.replacement, width);
        }
        for (std::size_t i = 0; i < count; ++i)
            pages_[changed[i].first] = std::move(changed[i].second);
        return true;
    }

private:
    std::vector<Checkpoint::Image> pages_;
    std::size_t size_;
};

}  // namespace dream::state
