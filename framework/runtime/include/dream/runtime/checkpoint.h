#pragma once

#include <cstddef>
#include <cstring>
#include <functional>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

namespace dream {

// A single machine lifetime, captured and restored on its guest thread. Keep
// stable destinations, never host object representations, locks or handles.
// Each restore reads the original copy, so loading a slot does not consume it.
class Checkpoint {
public:
    Checkpoint() = default;
    Checkpoint(Checkpoint&&) noexcept = default;
    Checkpoint& operator=(Checkpoint&&) noexcept = default;

    template <class... T>
    void keep(T&... fields) {
        (keep_one(fields), ...);
    }

    // Only for fixed storage whose address cannot change before restore.
    void bytes(void* target, std::size_t count) {
        if (!count)
            return;
        auto saved = std::make_shared_for_overwrite<std::byte[]>(count);
        std::memcpy(saved.get(), target, count);
        on_restore(
            [target, count, saved = std::move(saved)] { std::memcpy(target, saved.get(), count); });
    }

    void on_restore(std::function<void()> apply) { steps_.push_back(std::move(apply)); }

    void restore() const {
        for (const auto& apply : steps_) apply();
    }

private:
    template <class T>
    void keep_one(T& field) {
        static_assert(!std::is_pointer_v<T> && !std::is_const_v<T>);
        if constexpr (std::is_trivially_copyable_v<T>) {
            bytes(std::addressof(field), sizeof(field));
        } else {
            auto copy = std::make_shared<const T>(field);
            on_restore([&field, copy = std::move(copy)] { field = *copy; });
        }
    }

    std::vector<std::function<void()>> steps_;
};

}  // namespace dream
