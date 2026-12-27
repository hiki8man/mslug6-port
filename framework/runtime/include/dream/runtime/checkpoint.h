#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace dream {

// The byte stream is independent of this process. The restore actions are not:
// bind them again against the new machine, in the same order, before applying
// anything. The backing store can outlive the machine while the writer runs.
class Checkpoint {
public:
    using Buffer = std::vector<std::uint8_t>;
    using Image = std::shared_ptr<const Buffer>;

    enum class Scope { Full, Devices };
    Scope scope() const { return scope_; }

    explicit Checkpoint(Image source = {}, std::size_t reserve = 0, Scope scope = Scope::Full)
        : scope_(scope),
          output_(source ? nullptr : std::make_shared<Buffer>()),
          image_(source ? std::move(source) : output_) {
        if (output_)
            output_->reserve(reserve);
    }
    Checkpoint(Checkpoint&&) noexcept = default;
    Checkpoint& operator=(Checkpoint&&) noexcept = default;

    bool reading() const { return !output_; }
    Image image() const { return image_; }
    void finish() const { require(cursor_ == image_->size()); }

    static void require(bool ok) {
        if (!ok)
            throw Incompatible{};
    }

    // Some older images share an identity but differ in layout. Probe the whole
    // remaining stream before applying anything. Never retry unrelated failures.
    template <class Bind>
    bool try_read_tail(Bind bind) {
        require(reading());
        const auto start = cursor_;
        const auto count = steps_.size();
        try {
            bind();
            finish();
            return true;
        } catch (const Incompatible&) {
            steps_.resize(count);
            cursor_ = start;
            return false;
        }
    }

    template <class... T>
    void keep(T&... fields) {
        (keep_one(fields), ...);
    }

    // Only for fixed storage whose address cannot change before restore.
    void bytes(void* target, std::size_t count) {
        if (!count)
            return;
        const auto offset = transfer(target, count);
        on_restore([target, count, offset, image = image_.get()] {
            std::memcpy(target, image->data() + offset, count);
        });
    }

    // A fixed-size field with no permanent backing store. Generate it directly in
    // the output stream and defer applying input until the entire image is valid.
    template <typename Emit, typename Apply>
    void generated_bytes(std::size_t count, Emit emit, Apply apply) {
        const auto offset = cursor_;
        if (output_) {
            output_->resize(offset + count);
            emit(output_->data() + offset);
            cursor_ += count;
        } else {
            consume(count);
        }
        on_restore([offset, image = image_.get(), apply = std::move(apply)] {
            apply(image->data() + offset);
        });
    }

    // For metadata and temporary values. No restore action references the input.
    template <typename T>
    T value(T current) {
        static_assert(std::is_trivially_copyable_v<T> && !std::is_pointer_v<T>);
        const auto offset = transfer(&current, sizeof(T));
        if (reading())
            std::memcpy(&current, image_->data() + offset, sizeof(T));
        return current;
    }

    std::uint32_t count(std::size_t current, std::size_t limit) {
        require(current <= limit && current <= UINT32_MAX);
        const auto n = value(static_cast<std::uint32_t>(current));
        require(n <= limit);
        return n;
    }

    // Read or write one sequence of fixed-width words. All allocation sizes
    // are checked against the remaining input before allocating.
    template <class T>
    std::vector<T> sequence(const std::vector<T>& current) {
        static_assert(std::is_trivially_copyable_v<T> && !std::is_pointer_v<T>);
        const auto n = count(current.size(), (64u << 20) / sizeof(T));
        if (!n)
            return {};
        const auto offset = transfer(current.data(), n * sizeof(T));
        if (!reading())
            return current;
        std::vector<T> result(n);
        std::memcpy(result.data(), image_->data() + offset, n * sizeof(T));
        return result;
    }

    // Containers own their elements separately. Never serialize the container
    // object, its capacity, a host pointer or an installed callback.
    template <class T>
    void remember(T& target, T saved) {
        on_restore([&target, saved = std::move(saved)] { target = saved; });
    }

    void on_restore(std::function<void()> apply) { steps_.push_back(std::move(apply)); }

    void restore() const {
        finish();
        for (const auto& apply : steps_) apply();
    }

    // Let the slot loader report a layout mismatch without mistaking unrelated
    // exceptions (e.g. allocation failure) for an incompatible checkpoint.
    struct Incompatible : std::runtime_error {
        Incompatible() : std::runtime_error("incompatible checkpoint data") {}
    };

private:
    // Reading a generated field only advances the input cursor. It has no
    // source buffer to pass to the writer's vector insertion.
    std::size_t consume(std::size_t n) {
        const auto start = cursor_;
        require(start <= image_->size() && n <= image_->size() - start);
        cursor_ += n;
        return start;
    }

    std::size_t transfer(const void* src, std::size_t n) {
        if (!output_)
            return consume(n);
        const auto start = cursor_;
        const auto* p = static_cast<const std::uint8_t*>(src);
        output_->insert(output_->end(), p, p + n);
        cursor_ += n;
        return start;
    }

    template <class T>
    void keep_one(T& field) {
        static_assert(std::is_trivially_copyable_v<T> && !std::is_pointer_v<T> &&
                      !std::is_const_v<T>);
        if constexpr (std::is_same_v<T, bool>) {
            const auto flag = value(static_cast<std::uint8_t>(field));
            require(flag <= 1);
            remember(field, flag != 0);
        } else {
            bytes(std::addressof(field), sizeof(field));
        }
    }

    Scope scope_;
    std::shared_ptr<Buffer> output_;
    Image image_;
    std::size_t cursor_ = 0;
    std::vector<std::function<void()>> steps_;
};

}  // namespace dream
