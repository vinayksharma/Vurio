// The value types under the configuration manager: conversion between
// std::any and text, a property's value/default/modified state, and the
// change event handed to subscribers. Everything a setting read from YAML or
// typed at the console passes through these.

#include <gtest/gtest.h>
#include <any>
#include <chrono>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include "config/config_change_event.hpp"
#include "config/config_property.hpp"
#include "config/config_type_converter.hpp"

using namespace MediaDedup;

TEST(ConfigTypeConverterTest, ToStringCoversEveryStoredType)
{
    EXPECT_EQ(ConfigTypeConverter::toString(std::string("hello")), "hello");
    EXPECT_EQ(ConfigTypeConverter::toString(42), "42");
    EXPECT_EQ(ConfigTypeConverter::toString(-7), "-7");
    EXPECT_EQ(ConfigTypeConverter::toString(true), "true");
    EXPECT_EQ(ConfigTypeConverter::toString(false), "false");
    EXPECT_EQ(ConfigTypeConverter::toString(1.5), "1.500000");
    EXPECT_EQ(ConfigTypeConverter::toString(0.25f), "0.250000");
    EXPECT_EQ(ConfigTypeConverter::toString(123456789L), "123456789");
    EXPECT_EQ(ConfigTypeConverter::toString(-9000000000LL), "-9000000000");
    EXPECT_EQ(ConfigTypeConverter::toString(7U), "7");
    EXPECT_EQ(ConfigTypeConverter::toString(8UL), "8");
    EXPECT_EQ(ConfigTypeConverter::toString(9ULL), "9");
}

TEST(ConfigTypeConverterTest, EmptyAndUnknownValuesGetAPlaceholderNotAnException)
{
    EXPECT_EQ(ConfigTypeConverter::toString(std::any()), "<void>");
    const std::string odd = ConfigTypeConverter::toString(std::vector<int>{1, 2});
    ASSERT_GE(odd.size(), 2u);
    EXPECT_EQ(odd.front(), '<');
    EXPECT_EQ(odd.back(), '>');
    EXPECT_EQ(ConfigTypeConverter::toStringSafe(std::any(), "fallback"), "<void>");
    EXPECT_EQ(ConfigTypeConverter::toStringSafe(3), "3");
}

TEST(ConfigTypeConverterTest, BoolsParseTheUsualSpellingsInAnyCase)
{
    for (const char *yes : {"true", "TRUE", "True", "1", "yes", "YES", "on", "On"})
        EXPECT_TRUE(ConfigTypeConverter::fromString<bool>(yes)) << yes;
    for (const char *no : {"false", "FALSE", "0", "no", "No", "off", "OFF"})
        EXPECT_FALSE(ConfigTypeConverter::fromString<bool>(no)) << no;
    for (const char *bad : {"", "2", "maybe", " true", "truee", "y"})
    {
        EXPECT_THROW(ConfigTypeConverter::fromString<bool>(bad), TypeConversionError) << "'" << bad << "'";
        EXPECT_FALSE(ConfigTypeConverter::canConvertFromString<bool>(bad)) << "'" << bad << "'";
    }
}

TEST(ConfigTypeConverterTest, NumbersMustBeTheWholeString)
{
    EXPECT_EQ(ConfigTypeConverter::fromString<int>("42"), 42);
    EXPECT_EQ(ConfigTypeConverter::fromString<int>("-17"), -17);
    EXPECT_DOUBLE_EQ(ConfigTypeConverter::fromString<double>("0.75"), 0.75);
    EXPECT_DOUBLE_EQ(ConfigTypeConverter::fromString<double>("3"), 3.0);
    EXPECT_DOUBLE_EQ(ConfigTypeConverter::fromString<double>("1e3"), 1000.0);

    for (const char *bad : {"", "abc", "12abc", "4.5", "12 ", "99999999999999999999"})
        EXPECT_THROW(ConfigTypeConverter::fromString<int>(bad), TypeConversionError) << "'" << bad << "'";
    for (const char *bad : {"", "abc", "1.5x", "1.5 "})
        EXPECT_THROW(ConfigTypeConverter::fromString<double>(bad), TypeConversionError) << "'" << bad << "'";

    EXPECT_TRUE(ConfigTypeConverter::canConvertFromString<int>("7"));
    EXPECT_FALSE(ConfigTypeConverter::canConvertFromString<int>("7.5"));
    EXPECT_TRUE(ConfigTypeConverter::canConvertFromString<double>("7.5"));
    EXPECT_TRUE(ConfigTypeConverter::canConvertFromString<std::string>(""));
    EXPECT_EQ(ConfigTypeConverter::fromString<std::string>(" any text "), " any text ");
}

TEST(ConfigTypeConverterTest, SafeConversionFallsBackInsteadOfThrowing)
{
    EXPECT_EQ(ConfigTypeConverter::fromStringSafe<int>("12", -1), 12);
    EXPECT_EQ(ConfigTypeConverter::fromStringSafe<int>("twelve", -1), -1);
    EXPECT_TRUE(ConfigTypeConverter::fromStringSafe<bool>("nonsense", true));
    EXPECT_DOUBLE_EQ(ConfigTypeConverter::fromStringSafe<double>("x", 2.5), 2.5);
}

TEST(ConfigTypeConverterTest, AnyHelpersAreStrictAboutTheStoredType)
{
    const std::any value = ConfigTypeConverter::toAny(5);
    EXPECT_TRUE(ConfigTypeConverter::isType<int>(value));
    EXPECT_FALSE(ConfigTypeConverter::isType<double>(value));
    EXPECT_EQ(ConfigTypeConverter::fromAny<int>(value), 5);
    EXPECT_THROW(ConfigTypeConverter::fromAny<double>(value), TypeConversionError);
    EXPECT_THROW(ConfigTypeConverter::fromAny<std::string>(std::any()), TypeConversionError);
}

TEST(ConfigTypeConverterTest, TypeNamesAreReadable)
{
    EXPECT_EQ(ConfigTypeConverter::getTypeName(std::any()), "void");
    EXPECT_EQ(ConfigTypeConverter::getTypeName(std::string("s")), "string");
    EXPECT_EQ(ConfigTypeConverter::getTypeName(1), "int");
    EXPECT_EQ(ConfigTypeConverter::getTypeName(1.0), "double");
    EXPECT_EQ(ConfigTypeConverter::getTypeName(true), "bool");
    EXPECT_EQ(ConfigTypeConverter::getTypeName(1.0f), "float");
    EXPECT_EQ(ConfigTypeConverter::getTypeName(1L), "long");
    EXPECT_EQ(ConfigTypeConverter::getTypeName(1LL), "long long");
    EXPECT_EQ(ConfigTypeConverter::getTypeName(1U), "unsigned int");
    EXPECT_EQ(ConfigTypeConverter::getTypeName(1UL), "unsigned long");
    EXPECT_EQ(ConfigTypeConverter::getTypeName(1ULL), "unsigned long long");
    EXPECT_FALSE(ConfigTypeConverter::getTypeName(std::vector<int>{}).empty());
}

TEST(ConfigTypeConverterTest, EqualityNeedsTheSameTypeAndValue)
{
    EXPECT_TRUE(ConfigTypeConverter::areEqual(std::string("a"), std::string("a")));
    EXPECT_FALSE(ConfigTypeConverter::areEqual(std::string("a"), std::string("b")));
    EXPECT_TRUE(ConfigTypeConverter::areEqual(3, 3));
    EXPECT_FALSE(ConfigTypeConverter::areEqual(3, 4));
    EXPECT_TRUE(ConfigTypeConverter::areEqual(2.5, 2.5));
    EXPECT_TRUE(ConfigTypeConverter::areEqual(true, true));
    EXPECT_FALSE(ConfigTypeConverter::areEqual(true, false));
    EXPECT_TRUE(ConfigTypeConverter::areEqual(1.5f, 1.5f));
    EXPECT_TRUE(ConfigTypeConverter::areEqual(4L, 4L));
    EXPECT_TRUE(ConfigTypeConverter::areEqual(4LL, 4LL));
    EXPECT_TRUE(ConfigTypeConverter::areEqual(4U, 4U));
    EXPECT_TRUE(ConfigTypeConverter::areEqual(4UL, 4UL));
    EXPECT_FALSE(ConfigTypeConverter::areEqual(4ULL, 5ULL));

    EXPECT_FALSE(ConfigTypeConverter::areEqual(3, 3.0)) << "an int and a double are never equal";
    EXPECT_FALSE(ConfigTypeConverter::areEqual(3, 3L));
    EXPECT_FALSE(ConfigTypeConverter::areEqual(std::vector<int>{1}, std::vector<int>{1}))
        << "a type the converter does not know compares unequal";
}

TEST(ConfigTypeConverterTest, EmptyMeansBlankZeroOrFalse)
{
    EXPECT_TRUE(ConfigTypeConverter::isEmpty(std::string()));
    EXPECT_FALSE(ConfigTypeConverter::isEmpty(std::string(" ")));
    EXPECT_TRUE(ConfigTypeConverter::isEmpty(0));
    EXPECT_FALSE(ConfigTypeConverter::isEmpty(-1));
    EXPECT_TRUE(ConfigTypeConverter::isEmpty(0.0));
    EXPECT_FALSE(ConfigTypeConverter::isEmpty(0.1));
    EXPECT_TRUE(ConfigTypeConverter::isEmpty(false));
    EXPECT_FALSE(ConfigTypeConverter::isEmpty(true));
    EXPECT_TRUE(ConfigTypeConverter::isEmpty(0.0f));
    EXPECT_TRUE(ConfigTypeConverter::isEmpty(0L));
    EXPECT_TRUE(ConfigTypeConverter::isEmpty(0LL));
    EXPECT_TRUE(ConfigTypeConverter::isEmpty(0U));
    EXPECT_TRUE(ConfigTypeConverter::isEmpty(0UL));
    EXPECT_FALSE(ConfigTypeConverter::isEmpty(1ULL));
    EXPECT_FALSE(ConfigTypeConverter::isEmpty(std::vector<int>{})) << "an unknown type is never reported empty";
}

TEST(ConfigPropertyTest, StartsAtItsDefaultUnmodified)
{
    ConfigProperty p("cache.size_mb", 2048, "Cache size", "How much disk the cache may use", "256..65536");
    EXPECT_EQ(p.getKey(), "cache.size_mb");
    EXPECT_EQ(p.getDescription(), "Cache size");
    EXPECT_EQ(p.getLongDescription(), "How much disk the cache may use");
    EXPECT_EQ(p.getOptions(), "256..65536");
    EXPECT_EQ(p.getValueAs<int>(), 2048);
    EXPECT_EQ(std::any_cast<int>(p.getDefaultValue()), 2048);
    EXPECT_FALSE(p.isModified());
    EXPECT_EQ(p.getValueAsString(), "2048");
}

TEST(ConfigPropertyTest, SetFromStringFollowsTheDefaultsType)
{
    ConfigProperty count("n", 5);
    EXPECT_TRUE(count.setValueFromString("12"));
    EXPECT_EQ(count.getValueAs<int>(), 12);
    EXPECT_TRUE(count.isModified());
    EXPECT_FALSE(count.setValueFromString("twelve"));
    EXPECT_EQ(count.getValueAs<int>(), 12) << "a refused value changes nothing";

    ConfigProperty ratio("r", 0.5);
    EXPECT_TRUE(ratio.setValueFromString("0.75"));
    EXPECT_DOUBLE_EQ(ratio.getValueAs<double>(), 0.75);
    EXPECT_FALSE(ratio.setValueFromString("lots"));

    ConfigProperty flag("f", false);
    EXPECT_TRUE(flag.setValueFromString("on"));
    EXPECT_TRUE(flag.getValueAs<bool>());
    EXPECT_FALSE(flag.setValueFromString("maybe"));
    EXPECT_TRUE(flag.getValueAs<bool>());

    ConfigProperty name("s", std::string("a"));
    EXPECT_TRUE(name.setValueFromString(""));
    EXPECT_EQ(name.getValueAs<std::string>(), "");

    // A type with no text form cannot be set from the console.
    ConfigProperty list("l", std::vector<std::string>{"x"});
    EXPECT_FALSE(list.setValueFromString("y"));
    EXPECT_FALSE(list.isModified());
}

TEST(ConfigPropertyTest, ResetRestoresTheDefaultAndMarkUnmodifiedClearsTheFlag)
{
    ConfigProperty p("n", 5);
    ASSERT_TRUE(p.setValue(9));
    EXPECT_EQ(p.getValueAs<int>(), 9);
    EXPECT_TRUE(p.isModified());
    p.markUnmodified();
    EXPECT_FALSE(p.isModified());
    EXPECT_EQ(p.getValueAs<int>(), 9);

    p.resetToDefault();
    EXPECT_EQ(p.getValueAs<int>(), 5);
    EXPECT_TRUE(p.isModified()) << "a reset is a change that still has to be saved";

    ASSERT_TRUE(p.setValueFromFile(11));
    EXPECT_EQ(p.getValueAs<int>(), 11);
    EXPECT_EQ(std::any_cast<int>(p.getDefaultValue()), 5);
}

// YAML gives 3 where the default is 3.0, and the reverse: reads convert
// between the numeric types instead of returning nothing.
TEST(ConfigPropertyTest, NumericReadsConvertBetweenStoredAndAskedType)
{
    ConfigProperty as_int("k", 3);
    EXPECT_DOUBLE_EQ(as_int.getValueAs<double>(), 3.0);
    EXPECT_FLOAT_EQ(as_int.getValueAs<float>(), 3.0f);
    EXPECT_EQ(as_int.getValueAs<long>(), 3L);
    EXPECT_EQ(as_int.getValueAs<long long>(), 3LL);

    ConfigProperty as_double("k", 2.9);
    EXPECT_EQ(as_double.getValueAs<int>(), 2) << "truncated, as a cast";
    EXPECT_FLOAT_EQ(as_double.getValueAs<float>(), 2.9f);
    EXPECT_EQ(as_double.getValueAs<long>(), 2L);
    EXPECT_EQ(as_double.getValueAs<long long>(), 2LL);

    ConfigProperty as_float("k", 1.5f);
    EXPECT_DOUBLE_EQ(as_float.getValueAs<double>(), 1.5);
    EXPECT_EQ(as_float.getValueAs<int>(), 1);

    ConfigProperty as_long("k", 40L);
    EXPECT_EQ(as_long.getValueAs<int>(), 40);
    EXPECT_DOUBLE_EQ(as_long.getValueAs<double>(), 40.0);
    ConfigProperty as_long_long("k", 41LL);
    EXPECT_EQ(as_long_long.getValueAs<int>(), 41);
    EXPECT_DOUBLE_EQ(as_long_long.getValueAs<double>(), 41.0);

    // No sensible conversion: the type's zero value, never a throw.
    ConfigProperty text("k", std::string("abc"));
    EXPECT_EQ(text.getValueAs<int>(), 0);
    EXPECT_DOUBLE_EQ(text.getValueAs<double>(), 0.0);
    EXPECT_FALSE(text.getValueAs<bool>());
    EXPECT_EQ(as_int.getValueAs<std::string>(), "");

    const int implicit = as_int;
    EXPECT_EQ(implicit, 3);
}

TEST(ConfigPropertyTest, ValueAsStringListsAVectorOfStrings)
{
    EXPECT_EQ(ConfigProperty("l", std::vector<std::string>{}).getValueAsString(), "[]");
    EXPECT_EQ(ConfigProperty("l", std::vector<std::string>{"jpg"}).getValueAsString(), "[jpg]");
    EXPECT_EQ(ConfigProperty("l", std::vector<std::string>{"jpg", "raf", "heic"}).getValueAsString(), "[jpg, raf, heic]");
    EXPECT_EQ(ConfigProperty("b", true).getValueAsString(), "true");
    EXPECT_EQ(ConfigProperty("d", 0.5).getValueAsString(), "0.500000");
}

TEST(ConfigChangeEventTest, HasValueChangedComparesTypeAndValue)
{
    EXPECT_FALSE(ConfigChangeEvent("k", 1, 1).hasValueChanged());
    EXPECT_TRUE(ConfigChangeEvent("k", 1, 2).hasValueChanged());
    EXPECT_FALSE(ConfigChangeEvent("k", std::string("a"), std::string("a")).hasValueChanged());
    EXPECT_TRUE(ConfigChangeEvent("k", std::string("a"), std::string("b")).hasValueChanged());
    EXPECT_FALSE(ConfigChangeEvent("k", 0.5, 0.5).hasValueChanged());
    EXPECT_TRUE(ConfigChangeEvent("k", 0.5, 0.6).hasValueChanged());
    EXPECT_FALSE(ConfigChangeEvent("k", true, true).hasValueChanged());
    EXPECT_TRUE(ConfigChangeEvent("k", true, false).hasValueChanged());

    EXPECT_TRUE(ConfigChangeEvent("k", 1, 1.0).hasValueChanged()) << "a change of type is a change";
    EXPECT_TRUE(ConfigChangeEvent("k", std::any(), 1).hasValueChanged());
    EXPECT_TRUE(ConfigChangeEvent("k", 1L, 1L).hasValueChanged())
        << "types the event cannot compare are reported as changed, so no subscriber misses one";
}

TEST(ConfigChangeEventTest, DefaultsAndTextForm)
{
    ConfigChangeEvent programmatic("cache.size_mb", 1024, 2048);
    EXPECT_EQ(programmatic.key, "cache.size_mb");
    EXPECT_EQ(programmatic.source, "programmatic");
    EXPECT_FALSE(programmatic.is_file_update);
    const std::string text = programmatic.toString();
    EXPECT_NE(text.find("[CONFIG] cache.size_mb changed from 1024 to 2048"), std::string::npos) << text;
    EXPECT_NE(text.find("(source: programmatic, file_update: no)"), std::string::npos) << text;

    ConfigChangeEvent from_file("cache.location", std::string("a"), std::string("b"), "file", true);
    EXPECT_NE(from_file.toString().find("changed from 'a' to 'b' (source: file, file_update: yes)"), std::string::npos)
        << from_file.toString();

    EXPECT_NE(ConfigChangeEvent("f", false, true).toString().find("changed from false to true"), std::string::npos);
    EXPECT_NE(ConfigChangeEvent("d", 0.5, 1.5).toString().find("changed from 0.5 to 1.5"), std::string::npos);
    EXPECT_NE(ConfigChangeEvent("x", std::any(), 5L).toString().find("changed from <unknown> to <unknown>"), std::string::npos);
}

TEST(ConfigChangeEventTest, AgeGrowsFromTheMomentItWasRaised)
{
    ConfigChangeEvent event("k", 1, 2);
    EXPECT_GE(event.getAge().count(), 0);
    EXPECT_LT(event.getAge().count(), 5000);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    EXPECT_GE(event.getAge().count(), 25);
}

// ---- The watcher that reloads the configuration when its file changes ----

#include <atomic>
#include <filesystem>
#include <fstream>
#include <mutex>

#include "config/config_file_monitor.hpp"

namespace
{
    class ConfigFileMonitorTest : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            dir_ = std::filesystem::temp_directory_path() /
                   ("vurio_config_monitor_" + std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
            std::filesystem::remove_all(dir_);
            std::filesystem::create_directories(dir_);
            file_ = (dir_ / "config.yaml").string();
        }
        void TearDown() override { std::filesystem::remove_all(dir_); }

        void writeFile(const std::string &text = "a: 1\n") { std::ofstream(file_) << text; }

        // A save: the modification time moves forward by a clear margin,
        // whatever the filesystem's timestamp granularity.
        void touch()
        {
            bump_ += std::chrono::seconds(5);
            std::filesystem::last_write_time(file_, std::filesystem::file_time_type::clock::now() + bump_);
        }

        static bool waitFor(const std::function<bool()> &done, std::chrono::milliseconds limit = std::chrono::milliseconds(5000))
        {
            const auto deadline = std::chrono::steady_clock::now() + limit;
            while (!done())
            {
                if (std::chrono::steady_clock::now() > deadline)
                    return false;
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            return true;
        }

        std::filesystem::path dir_;
        std::string file_;
        std::chrono::seconds bump_{0};
    };
} // namespace

TEST_F(ConfigFileMonitorTest, AnUntouchedFileIsNotAChange)
{
    writeFile();
    ConfigFileMonitor monitor(file_, std::chrono::milliseconds(250));
    int calls = 0;
    monitor.setFileChangeCallback([&](const std::string &) { ++calls; });

    EXPECT_EQ(monitor.getFilePath(), file_);
    EXPECT_EQ(monitor.getCheckInterval(), std::chrono::milliseconds(250));
    monitor.setCheckInterval(std::chrono::milliseconds(40));
    EXPECT_EQ(monitor.getCheckInterval(), std::chrono::milliseconds(40));
    EXPECT_FALSE(monitor.isRunning());

    EXPECT_FALSE(monitor.checkFileChanged());
    EXPECT_FALSE(monitor.forceCheck());
    EXPECT_EQ(calls, 0);
}

TEST_F(ConfigFileMonitorTest, ASavedFileIsAChangeAndForceCheckReportsIt)
{
    writeFile();
    ConfigFileMonitor monitor(file_);
    std::string notified;
    monitor.setFileChangeCallback([&](const std::string &path) { notified = path; });

    touch();
    EXPECT_TRUE(monitor.checkFileChanged());
    EXPECT_TRUE(notified.empty()) << "checking does not notify";
    EXPECT_TRUE(monitor.forceCheck());
    EXPECT_EQ(notified, file_);
}

TEST_F(ConfigFileMonitorTest, AMissingFileIsNoChangeUntilItAppears)
{
    ConfigFileMonitor monitor(file_);
    int calls = 0;
    monitor.setFileChangeCallback([&](const std::string &) { ++calls; });
    EXPECT_FALSE(monitor.checkFileChanged());
    EXPECT_FALSE(monitor.forceCheck());
    EXPECT_EQ(calls, 0);

    writeFile();
    EXPECT_TRUE(monitor.checkFileChanged()) << "a file created after the monitor is a change";

    std::filesystem::remove(file_);
    EXPECT_FALSE(monitor.checkFileChanged()) << "a deleted file is not a change to reload";
}

TEST_F(ConfigFileMonitorTest, StartAndStopAreIdempotent)
{
    writeFile();
    ConfigFileMonitor monitor(file_, std::chrono::milliseconds(5));
    EXPECT_FALSE(monitor.stop()) << "not running yet";
    EXPECT_TRUE(monitor.start());
    EXPECT_TRUE(monitor.isRunning());
    EXPECT_FALSE(monitor.start()) << "already running";
    EXPECT_TRUE(monitor.stop());
    EXPECT_FALSE(monitor.isRunning());
    EXPECT_FALSE(monitor.stop());
    EXPECT_TRUE(monitor.start()) << "it can be started again";
    EXPECT_TRUE(monitor.stop());
}

TEST_F(ConfigFileMonitorTest, TheLoopNotifiesOncePerSave)
{
    writeFile();
    ConfigFileMonitor monitor(file_, std::chrono::milliseconds(5));
    std::atomic<int> calls{0};
    std::mutex path_mutex;
    std::string last_path;
    monitor.setFileChangeCallback([&](const std::string &path) {
        std::lock_guard<std::mutex> lock(path_mutex);
        last_path = path;
        ++calls;
    });
    ASSERT_TRUE(monitor.start());

    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    EXPECT_EQ(calls.load(), 0) << "nothing was saved";

    touch();
    ASSERT_TRUE(waitFor([&] { return calls.load() >= 1; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    EXPECT_EQ(calls.load(), 1) << "one save, one notification, however many times the loop looks";
    {
        std::lock_guard<std::mutex> lock(path_mutex);
        EXPECT_EQ(last_path, file_);
    }

    touch();
    ASSERT_TRUE(waitFor([&] { return calls.load() >= 2; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    EXPECT_EQ(calls.load(), 2);

    EXPECT_TRUE(monitor.stop());
    touch();
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    EXPECT_EQ(calls.load(), 2) << "a stopped monitor is silent";
}

TEST_F(ConfigFileMonitorTest, TheLoopSurvivesWithNoCallbackAndTheDestructorStopsIt)
{
    writeFile();
    {
        ConfigFileMonitor monitor(file_, std::chrono::milliseconds(5));
        ASSERT_TRUE(monitor.start());
        touch();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        EXPECT_TRUE(monitor.isRunning());
        EXPECT_FALSE(monitor.checkFileChanged()) << "the loop took note of the save";
    } // destroyed while running: must join, not terminate
    SUCCEED();
}
