#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <spdlog/sinks/null_sink.h>

#include "common/config.hpp"
#include "control/runtime_config.hpp"

namespace cdn::control {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;
using Result = RuntimeConfig::Result;

class RuntimeConfigTest : public ::testing::Test {
protected:
    void TearDown() override {
        std::error_code ignored;
        fs::remove_all(directory_, ignored);
    }

    std::unique_ptr<RuntimeConfig> open(const std::string& file) {
        return std::make_unique<RuntimeConfig>(
            "router", file,
            [this](const json& settings) {
                if (settings == "bad") {
                    throw common::ConfigError("bad settings");
                }
                applied_.push_back(settings);
            },
            std::make_shared<spdlog::logger>("test",
                                             std::make_shared<spdlog::sinks::null_sink_mt>()));
    }

    fs::path directory_ =
        fs::temp_directory_path() / ("cdn-state-" + std::to_string(std::random_device{}()));
    std::string file_ = (directory_ / "deep" / "state.json").string();
    std::vector<json> applied_;
};

TEST_F(RuntimeConfigTest, KeepsTheLatestVersionForTheNextStart) {
    {
        const auto config = open(file_);
        config->restore();
        EXPECT_EQ(config->version(), 0);
        EXPECT_EQ(config->set({{"version", 3}, {"router", "a"}}), Result::Applied);
        EXPECT_EQ(config->set({{"version", 2}, {"router", "old"}}), Result::Outdated);
        EXPECT_EQ(config->set({{"version", 4}, {"router", "b"}}), Result::Applied);
        EXPECT_THROW(config->set({{"version", 5}, {"router", "bad"}}), common::ConfigError);
        EXPECT_EQ(config->version(), 4);
    }
    EXPECT_EQ(applied_, (std::vector<json>{"a", "b"}));
    const auto next = open(file_);
    next->restore();
    EXPECT_EQ(next->version(), 4);
    EXPECT_EQ(applied_.back(), "b");
    EXPECT_FALSE(fs::exists(file_ + ".tmp"));
}

TEST_F(RuntimeConfigTest, RefusesOtherDocuments) {
    const auto config = open("");
    for (const auto* text :
         {"[]", "{}", R"({"version": 1})", R"({"router": "a"})", R"({"version": 0, "router": "a"})",
          R"({"version": "1", "router": "a"})", R"({"version": 1.5, "router": "a"})",
          R"({"version": 1, "edge": "a"})", R"({"version": 1, "router": "a", "x": 1})",
          R"({"version": 18446744073709551615, "router": "a"})"}) {
        EXPECT_THROW(config->set(json::parse(text)), common::ConfigError) << text;
    }
    EXPECT_TRUE(applied_.empty());
}

TEST_F(RuntimeConfigTest, StartsInSpiteOfADamagedFile) {
    fs::create_directories(directory_);
    const auto file = (directory_ / "state.json").string();
    for (const auto* text : {"", "{", R"({"version": 9, "router": "bad"})"}) {
        std::ofstream(file, std::ios::trunc) << text;
        const auto config = open(file);
        config->restore();
        EXPECT_EQ(config->version(), 0) << text;
    }
    // Settings that cannot be saved still apply.
    const auto config = open((directory_ / "state.json" / "x").string());
    EXPECT_EQ(config->set({{"version", 1}, {"router", "a"}}), Result::Applied);
    EXPECT_EQ(config->version(), 1);
}

}  // namespace
}  // namespace cdn::control
