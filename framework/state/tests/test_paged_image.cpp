#include <array>
#include <cstdint>
#include <cstring>

#include "doctest.h"
#include "state/paged_image.h"
#include "state/slot_store.h"

namespace {
using dream::Checkpoint;
using dream::state::PagedImage;
using Edit = PagedImage::WordEdit;
constexpr auto pageBytes = PagedImage::page_size;

TEST_CASE("state pages share equal bytes and preserve a changing tail length") {
    Checkpoint::Buffer bytes(2 * pageBytes + 5, 0);
    const PagedImage first(bytes);
    REQUIRE(first.pages().size() == 3);
    CHECK(first.unique_bytes_since(nullptr) == bytes.size());
    const PagedImage same(bytes, &first);
    CHECK(same.unique_bytes_since(&first) == 0);

    bytes[pageBytes] = 42;
    bytes.pop_back();
    const PagedImage changed(bytes, &same);
    CHECK(changed.unique_bytes_since(&same) == pageBytes + 4);
    CHECK(changed.pages()[0] == same.pages()[0]);
    CHECK(changed.pages()[1] != same.pages()[1]);
    CHECK(changed.pages()[2] != same.pages()[2]);
    const dream::boot::SlotData flat = changed.image();
    CHECK(*flat == bytes);
    CHECK(first.image()->size() == bytes.size() + 1);

    const PagedImage empty({}, &changed);
    CHECK(empty.pages().empty());
    CHECK(empty.image()->empty());
}

TEST_CASE("state word updates copy only edited pages and keep older snapshots intact") {
    Checkpoint::Buffer bytes(2 * pageBytes + 2, 0);
    const PagedImage previous(bytes);
    PagedImage current(bytes, &previous);
    const std::array edits{Edit{3, 0, 9}, Edit{pageBytes - 2, 0, 7}, Edit{pageBytes, 0, 0},
                           Edit{pageBytes * 2, 0, 42}};
    REQUIRE(current.replace_words(edits));
    CHECK(current.unique_bytes_since(&previous) == pageBytes + 2);
    CHECK(current.pages()[1] == previous.pages()[1]);
    CHECK(*previous.image() == bytes);
    for (const auto& e : edits)
        std::memcpy(bytes.data() + e.offset, &e.replacement, sizeof(e.replacement));
    CHECK(*current.image() == bytes);
}

TEST_CASE("invalid state edits leave every page unchanged") {
    const Checkpoint::Buffer bytes(pageBytes + 2, 0);
    const PagedImage previous(bytes);
    PagedImage current(bytes, &previous);
    for (const auto& bad :
         {Edit{1, 0, 3}, Edit{4, 0, 3}, Edit{pageBytes - 1, 0, 3}, Edit{pageBytes, 1, 3},
          Edit{pageBytes + 1, 0, 3}, Edit{SIZE_MAX, 0, 3}}) {
        CHECK_FALSE(current.replace_words(std::array{Edit{3, 0, 5}, bad}));
        CHECK(current.unique_bytes_since(&previous) == 0);
        CHECK(*current.image() == bytes);
    }
}
}  // namespace
