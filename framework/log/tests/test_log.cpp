#include "dream/log.h"
#include "../file_sink.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
#include "doctest.h"

namespace dream::log {
namespace {
namespace fs = std::filesystem;

struct Sandbox {
    fs::path dir = fs::temp_directory_path() /
                   ("dream-log-test-" + std::to_string(
                         std::chrono::steady_clock::now().time_since_epoch().count()));
    Sandbox() { REQUIRE(fs::create_directory(dir)); }
    ~Sandbox() {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }

    std::string log_text() const {
        std::string result;
        for (const auto& entry : fs::directory_iterator(dir)) {
            if (entry.path().extension() == ".log") {
                std::ifstream in(entry.path());
                result.append(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            }
        }
        return result;
    }
};

TEST_CASE("disabled logging and unavailable output never evaluate log arguments") {
    Sandbox temp;
    int calls = 0;
    {
        Session owner;
        Settings settings;
        settings.enabled = false;
        start(temp.dir, settings, "disabled");
        DREAM_LOG_ERROR(Core, "Unexpected %d", ++calls);
    }
    CHECK(fs::is_empty(temp.dir));
    {
        Session owner;
        std::ofstream(temp.dir / "file") << "original";
        start(temp.dir / "file", Settings{}, "unwritable");
        DREAM_LOG_INFO(Core, "Unexpected %d", ++calls);
    }
    CHECK(calls == 0);
    CHECK(fs::file_size(temp.dir / "file") == 8);
}

TEST_CASE("module thresholds, warning suppression and orderly shutdown survive multiple workers") {
    Sandbox temp;
    int calls = 0;
    {
        Session owner;
        Settings settings;
        settings.modules[static_cast<std::size_t>(Module::Netplay)] = Level::Debug;
        start(temp.dir, settings, "one session");
        REQUIRE(enabled(Module::Netplay, Level::Debug));
        CHECK_FALSE(enabled(Module::Count, Level::Error));
        start(temp.dir / "second", Settings{}, "ignored restart");
        DREAM_LOG_DEBUG(Audio, "Unexpected %d", ++calls);
        DREAM_LOG_TRACE(Netplay, "Unexpected %d", ++calls);
        DREAM_LOG_WARN(Audio, "repeated");
        DREAM_LOG_WARN(Audio, "repeated");
        std::thread a([] {
            for (int i = 0; i < 40; ++i)
                DREAM_LOG_DEBUG(Netplay, "confirmed %d", i);
        });
        std::thread b([] {
            for (int i = 0; i < 40; ++i)
                DREAM_LOG_INFO(Video, "present %d", i);
        });
        a.join();
        b.join();
        DREAM_LOG_ERROR(CPU, "last\nevent");
    }
    CHECK(calls == 0);
    CHECK_FALSE(fs::exists(temp.dir / "second"));
    const auto text = temp.log_text();
    CHECK(text.find("one session") != std::string::npos);
    CHECK(text.find("[DEBUG] [netplay] confirmed 39") != std::string::npos);
    CHECK(text.find("[INFO ] [video] present 39") != std::string::npos);
    CHECK(text.find("[ERROR] [cpu] last event") != std::string::npos);
    CHECK(text.find("repeated_warnings=1") != std::string::npos);
    CHECK_FALSE(enabled(Module::Core, Level::Info));
}

TEST_CASE("retention keeps live files and unrelated user files") {
    Sandbox temp;
    std::ofstream(temp.dir / "private.log") << "keep";
    std::ofstream(temp.dir / "20200101-010203-000-1.dmp") << "keep";
    std::ofstream(temp.dir / u8"无关.log") << "keep";
    detail::FileSink active;
    REQUIRE(active.open(temp.dir));
    for (unsigned n = 0; n < 12; ++n) {
        detail::FileSink sink;
        REQUIRE(sink.open(temp.dir));
        CHECK(sink.path() != active.path());
        REQUIRE(fs::exists(active.path()));
    }
    CHECK(fs::file_size(temp.dir / "private.log") == 4);
    CHECK(fs::file_size(temp.dir / u8"无关.log") == 4);
    CHECK(fs::file_size(temp.dir / "20200101-010203-000-1.dmp") == 4);
    const auto entries = std::distance(fs::directory_iterator(temp.dir), fs::directory_iterator{});
    CHECK(entries >= 13);
    CHECK(entries <= 14);
}

TEST_CASE("file size cap stops the writer and leaves room for exception diagnostics") {
    Sandbox temp;
    fs::path path;
    {
        detail::FileSink sink;
        REQUIRE(sink.open(temp.dir));
        path = sink.path();
        const std::string block(65536, 'x');
        for (int i = 0; i < 79; ++i)
            REQUIRE(sink.append(block));
        CHECK_FALSE(sink.append(block));
    }
    CHECK(fs::file_size(path) < 5 * 1024 * 1024);
}

#ifdef _WIN32
TEST_CASE("Windows filter writes only the exception code by default and restores its predecessor") {
    Sandbox temp;
    auto previous = SetUnhandledExceptionFilter(nullptr);
    {
        Session owner;
        start(temp.dir, Settings{}, "test");
        auto filter = SetUnhandledExceptionFilter(nullptr);
        SetUnhandledExceptionFilter(filter);
        REQUIRE(filter != nullptr);
        EXCEPTION_RECORD fault{};
        fault.ExceptionCode = 0xC0000005u;
        EXCEPTION_POINTERS pointers{&fault, nullptr};
        CHECK(filter(&pointers) == EXCEPTION_CONTINUE_SEARCH);
    }
    CHECK(SetUnhandledExceptionFilter(previous) == nullptr);
    CHECK(temp.log_text().find("code=0xC0000005") != std::string::npos);
    for (const auto& entry : fs::directory_iterator(temp.dir))
        CHECK(entry.path().extension() == ".log");
}
#endif
}  // namespace
}  // namespace dream::log
