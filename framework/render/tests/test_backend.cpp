#include "dream/render/backend.h"

#include "doctest.h"

namespace {
using namespace dream::render;
constexpr std::array windows64{Backend::Direct3D11, Backend::Vulkan, Backend::Direct3D9Ex,
                               Backend::OpenGL};
constexpr std::array windows32{Backend::Direct3D11, Backend::Direct3D9Ex, Backend::Direct3D9,
                               Backend::OpenGL};

TEST_CASE("window thread: contexts and device resets stay on their owner") {
    CHECK(requires_window_thread(Backend::OpenGL));
    CHECK(requires_window_thread(Backend::Direct3D9Ex));
    CHECK(requires_window_thread(Backend::Direct3D9));
    CHECK_FALSE(requires_window_thread(Backend::Direct3D11));
    CHECK_FALSE(requires_window_thread(Backend::Vulkan));
}

template <std::size_t N>
void check_backend_order(const std::array<Backend, N>& available) {
    CHECK(backend_order(Backend::Automatic, available) == available);
    for (const auto first : available) {
        auto order = backend_order(first, available);
        CHECK(order.front() == first);
        CHECK(std::is_permutation(order.begin(), order.end(), available.begin()));
        // Simulate all combinations of supported and unsupported graphics drivers.
        for (unsigned mask = 0; mask < (1u << N); ++mask) {
            auto works = [&](Backend b) {
                const auto pos = std::find(available.begin(), available.end(), b);
                return mask & (1u << static_cast<unsigned>(pos - available.begin()));
            };
            auto found = std::find_if(order.begin(), order.end(), works);
            if (!mask)
                CHECK(found == order.end());
            else {
                REQUIRE(found != order.end());
                const auto expected =
                    works(first) ? first : *std::find_if(available.begin(), available.end(), works);
                CHECK(*found == expected);
            }
        }
    }
}

TEST_CASE("renderer selection: prefer the requested device and try each remaining backend once") {
    check_backend_order(windows64);
    check_backend_order(windows32);
    constexpr std::array only_dx11{Backend::Direct3D11};
    CHECK(backend_order(Backend::OpenGL, only_dx11) == only_dx11);
    CHECK(backend_order(Backend::Direct3D9, windows64) == windows64);
    CHECK(backend_order(Backend::Vulkan, windows32) == windows32);
}

TEST_CASE("Windows: classic D3D9 and 9Ex are separate renderer settings") {
    CHECK(parse_backend("dx9") == Backend::Direct3D9Ex);
    CHECK(parse_backend(backend_key(Backend::Direct3D9)) == Backend::Direct3D9);
    CHECK(is_d3d9(Backend::Direct3D9Ex));
    CHECK(is_d3d9(Backend::Direct3D9));
    CHECK_FALSE(is_d3d9(Backend::Direct3D11));
    CHECK_FALSE(supports_advanced_filters(Backend::Direct3D9));
}

TEST_CASE("renderer settings: config values round trip and advanced filters need compute") {
    for (const auto backend : windows64) CHECK(parse_backend(backend_key(backend)) == backend);
    CHECK(parse_backend("auto") == Backend::Automatic);
    CHECK(parse_backend("unknown") == Backend::Automatic);
    CHECK(parse_backend("dx9ex") == Backend::Direct3D9Ex);
    CHECK(parse_backend("gl") == Backend::OpenGL);
    CHECK(supports_advanced_filters(Backend::Vulkan));
    CHECK(supports_advanced_filters(Backend::Direct3D11));
    CHECK_FALSE(supports_advanced_filters(Backend::Direct3D9Ex));
    CHECK_FALSE(supports_advanced_filters(Backend::OpenGL));
}
}  // namespace
