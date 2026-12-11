// TIFF files are checked with libtiff before they reach the decoder: a
// truncated or mislabelled .tif must be reported as an error on that file,
// not crash or stall the pipeline.

#include <gtest/gtest.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>

#include "media_processors/image/backends/tiff_validator.hpp"

using MediaDedup::TiffValidator;

class TiffValidatorTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        dir_ = std::filesystem::temp_directory_path() /
               ("vurio_tiff_validator_" + std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
        std::filesystem::remove_all(dir_);
        std::filesystem::create_directories(dir_);
    }
    void TearDown() override { std::filesystem::remove_all(dir_); }

    std::string write(const std::string &name, const std::vector<unsigned char> &bytes)
    {
        const std::string path = (dir_ / name).string();
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        return path;
    }

    std::string writeRealTiff(const std::string &name)
    {
        const std::string path = (dir_ / name).string();
        cv::Mat image(8, 12, CV_8UC3, cv::Scalar(10, 120, 240));
        EXPECT_TRUE(cv::imwrite(path, image));
        return path;
    }

    std::filesystem::path dir_;
};

TEST_F(TiffValidatorTest, RecognisesTheExtensionInAnyCase)
{
    EXPECT_TRUE(TiffValidator::isTiffFile("/a/b/scan.tif"));
    EXPECT_TRUE(TiffValidator::isTiffFile("/a/b/scan.tiff"));
    EXPECT_TRUE(TiffValidator::isTiffFile("SCAN.TIF"));
    EXPECT_TRUE(TiffValidator::isTiffFile("Scan.TiFf"));
    EXPECT_FALSE(TiffValidator::isTiffFile("/a/b/scan.jpg"));
    EXPECT_FALSE(TiffValidator::isTiffFile("/a/b/tiff"));
    EXPECT_FALSE(TiffValidator::isTiffFile("/a/b/scan.tif.bak"));
    EXPECT_FALSE(TiffValidator::isTiffFile(""));
}

TEST_F(TiffValidatorTest, AcceptsARealTiffUnderEitherExtension)
{
    for (const char *name : {"ok.tif", "ok.TIFF"})
    {
        auto result = TiffValidator::validate(writeRealTiff(name));
        EXPECT_TRUE(result.is_valid) << name << ": " << result.error_message;
        EXPECT_EQ(result.error_code, 0);
    }
}

TEST_F(TiffValidatorTest, MissingFileIsItsOwnError)
{
    auto result = TiffValidator::validate((dir_ / "nope.tif").string());
    EXPECT_FALSE(result.is_valid);
    EXPECT_EQ(result.error_code, -1);
    EXPECT_FALSE(result.error_message.empty());
}

TEST_F(TiffValidatorTest, AFileWithAnotherExtensionIsNotATiffEvenIfItsBytesAre)
{
    const std::string real = writeRealTiff("real.tif");
    const std::string renamed = (dir_ / "real.jpg").string();
    std::filesystem::copy_file(real, renamed);
    auto result = TiffValidator::validate(renamed);
    EXPECT_FALSE(result.is_valid);
    EXPECT_EQ(result.error_code, -2);
}

TEST_F(TiffValidatorTest, WrongOrShortMagicBytesAreCorrupt)
{
    // A JPEG saved with a .tif name.
    auto jpeg = TiffValidator::validate(write("jpeg.tif", {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 'J', 'F', 'I', 'F'}));
    EXPECT_FALSE(jpeg.is_valid);
    EXPECT_EQ(jpeg.error_code, -3);

    EXPECT_EQ(TiffValidator::validate(write("empty.tif", {})).error_code, -3);
    EXPECT_EQ(TiffValidator::validate(write("short.tif", {0x49, 0x49, 0x2A})).error_code, -3);
    // The byte-order mark and the 42 must agree.
    EXPECT_EQ(TiffValidator::validate(write("mixed.tif", {0x49, 0x49, 0x00, 0x2A, 0, 0, 0, 8})).error_code, -3);
}

TEST_F(TiffValidatorTest, AHeaderWithNoImageBehindItIsCorrupt)
{
    // Little-endian and big-endian headers pointing at a directory that is
    // not there.
    auto little = TiffValidator::validate(write("le.tif", {0x49, 0x49, 0x2A, 0x00, 0x08, 0x00, 0x00, 0x00}));
    EXPECT_FALSE(little.is_valid);
    EXPECT_EQ(little.error_code, -3);
    auto big = TiffValidator::validate(write("be.tif", {0x4D, 0x4D, 0x00, 0x2A, 0x00, 0x00, 0x00, 0x08}));
    EXPECT_FALSE(big.is_valid);
    EXPECT_EQ(big.error_code, -3);
}

TEST_F(TiffValidatorTest, ATruncatedTiffIsCorrupt)
{
    const std::string real = writeRealTiff("whole.tif");
    std::ifstream in(real, std::ios::binary);
    std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    ASSERT_GT(bytes.size(), 16u);
    bytes.resize(12); // header survives, the directory does not
    auto result = TiffValidator::validate(write("cut.tif", bytes));
    EXPECT_FALSE(result.is_valid);
    EXPECT_EQ(result.error_code, -3);
}
