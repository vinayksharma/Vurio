// QW-6 (backend_optimization_plan.md): the pair-comparison hot path was
// refactored (cached logger instead of a per-call global registry lookup).
// These tests pin computeEmbeddingSimilarity's semantics through that and any
// future hot-loop refactor (DF-1 will replace the byte-copies next).

#include <gtest/gtest.h>
#include <cstdint>
#include <cstring>
#include <vector>

#include "media_processors/similarity/similarity_calculator.hpp"

using MediaDedup::SimilarityCalculator;

namespace
{
    std::vector<std::uint8_t> toBytes(const std::vector<float> &values)
    {
        std::vector<std::uint8_t> bytes(values.size() * sizeof(float));
        std::memcpy(bytes.data(), values.data(), bytes.size());
        return bytes;
    }
} // namespace

TEST(SimilarityCalculatorTest, IdenticalEmbeddingsScoreOne)
{
    std::vector<float> v(512, 0.5f);
    auto b = toBytes(v);
    EXPECT_NEAR(SimilarityCalculator::computeEmbeddingSimilarity(b, b, 512), 1.0, 1e-6);
}

TEST(SimilarityCalculatorTest, CosineIsScaleInvariant)
{
    std::vector<float> v1(512), v2(512);
    for (int i = 0; i < 512; ++i)
    {
        v1[i] = static_cast<float>(i % 7) - 3.0f;
        v2[i] = 2.5f * v1[i]; // same direction, different magnitude
    }
    EXPECT_NEAR(SimilarityCalculator::computeEmbeddingSimilarity(toBytes(v1), toBytes(v2), 512),
                1.0, 1e-6);
}

TEST(SimilarityCalculatorTest, OrthogonalEmbeddingsScoreZero)
{
    std::vector<float> v1(4, 0.0f), v2(4, 0.0f);
    v1[0] = 1.0f; // e0
    v2[1] = 1.0f; // e1
    EXPECT_NEAR(SimilarityCalculator::computeEmbeddingSimilarity(toBytes(v1), toBytes(v2), 4),
                0.0, 1e-6);
}

TEST(SimilarityCalculatorTest, OppositeEmbeddingsScoreMinusOne)
{
    std::vector<float> v1(64), v2(64);
    for (int i = 0; i < 64; ++i)
    {
        v1[i] = static_cast<float>(i + 1);
        v2[i] = -v1[i];
    }
    EXPECT_NEAR(SimilarityCalculator::computeEmbeddingSimilarity(toBytes(v1), toBytes(v2), 64),
                -1.0, 1e-6);
}

TEST(SimilarityCalculatorTest, DegenerateInputsScoreZero)
{
    std::vector<float> v(512, 0.25f);
    auto good = toBytes(v);

    // Empty input.
    EXPECT_EQ(SimilarityCalculator::computeEmbeddingSimilarity({}, good, 512), 0.0);
    EXPECT_EQ(SimilarityCalculator::computeEmbeddingSimilarity(good, {}, 512), 0.0);

    // Size mismatch vs the declared dimension.
    auto short_blob = toBytes(std::vector<float>(256, 0.25f));
    EXPECT_EQ(SimilarityCalculator::computeEmbeddingSimilarity(short_blob, good, 512), 0.0);

    // Zero-norm vector.
    auto zeros = toBytes(std::vector<float>(512, 0.0f));
    EXPECT_EQ(SimilarityCalculator::computeEmbeddingSimilarity(zeros, good, 512), 0.0);
}

// ---- DF-1: normalized dot-product fast path ------------------------------

TEST(SimilarityCalculatorTest, DotSimilarityMatchesLegacyCosine)
{
    // Two arbitrary (unnormalized) vectors: normalizing then taking the bare
    // dot product must agree with the legacy blob-based cosine.
    std::vector<float> v1(512), v2(512);
    for (int i = 0; i < 512; ++i)
    {
        v1[i] = 0.001f * static_cast<float>((i * 37) % 101) - 0.05f;
        v2[i] = 0.002f * static_cast<float>((i * 53) % 89) - 0.07f;
    }

    const double legacy = SimilarityCalculator::computeEmbeddingSimilarity(toBytes(v1), toBytes(v2), 512);

    std::vector<float> n1 = v1, n2 = v2;
    ASSERT_TRUE(SimilarityCalculator::l2NormalizeInPlace(n1.data(), 512));
    ASSERT_TRUE(SimilarityCalculator::l2NormalizeInPlace(n2.data(), 512));
    const double fast = SimilarityCalculator::dotSimilarity(n1.data(), n2.data(), 512);

    EXPECT_NEAR(fast, legacy, 1e-5);
}

TEST(SimilarityCalculatorTest, L2NormalizeProducesUnitNorm)
{
    std::vector<float> v(64, 3.0f);
    ASSERT_TRUE(SimilarityCalculator::l2NormalizeInPlace(v.data(), 64));
    double norm_sq = 0.0;
    for (float x : v)
        norm_sq += static_cast<double>(x) * x;
    EXPECT_NEAR(norm_sq, 1.0, 1e-6);
    // Self-similarity of a unit vector is exactly 1 (post-clamp).
    EXPECT_NEAR(SimilarityCalculator::dotSimilarity(v.data(), v.data(), 64), 1.0, 1e-6);
}

TEST(SimilarityCalculatorTest, L2NormalizeRejectsZeroVector)
{
    std::vector<float> zeros(128, 0.0f);
    EXPECT_FALSE(SimilarityCalculator::l2NormalizeInPlace(zeros.data(), 128));
}

// ---- pHash, raw conversions and feature matching ----

namespace
{
    // The blob computeFeatureSimilarity reads: count, keypoint dimension,
    // descriptor bytes, then every keypoint (floats), then every descriptor.
    std::vector<std::uint8_t> featureBlob(const std::vector<std::vector<std::uint8_t>> &descriptors, int kp_dim = 2)
    {
        std::vector<std::uint8_t> blob;
        auto put32 = [&blob](std::int32_t v) {
            std::uint8_t b[4];
            std::memcpy(b, &v, 4);
            blob.insert(blob.end(), b, b + 4);
        };
        put32(static_cast<std::int32_t>(descriptors.size()));
        put32(kp_dim);
        put32(descriptors.empty() ? 0 : static_cast<std::int32_t>(descriptors[0].size()));
        for (size_t i = 0; i < descriptors.size(); ++i)
            for (int k = 0; k < kp_dim; ++k)
            {
                float f = static_cast<float>(i * 10 + k);
                std::uint8_t b[4];
                std::memcpy(b, &f, 4);
                blob.insert(blob.end(), b, b + 4);
            }
        for (const auto &d : descriptors)
            blob.insert(blob.end(), d.begin(), d.end());
        return blob;
    }
} // namespace

TEST(SimilarityCalculatorTest, HammingDistanceCountsDifferingBits)
{
    EXPECT_EQ(SimilarityCalculator::hammingDistance({0x00, 0xFF}, {0x00, 0xFF}), 0);
    EXPECT_EQ(SimilarityCalculator::hammingDistance({0x00}, {0xFF}), 8);
    EXPECT_EQ(SimilarityCalculator::hammingDistance({0b10101010, 0x01}, {0b01010101, 0x00}), 9);
    EXPECT_EQ(SimilarityCalculator::hammingDistance({}, {}), 0);
    EXPECT_EQ(SimilarityCalculator::hammingDistance({0x00}, {0x00, 0x00}), -1) << "different lengths cannot be compared";
}

TEST(SimilarityCalculatorTest, PhashSimilarityIsTheShareOfMatchingBits)
{
    const std::vector<std::uint8_t> a(8, 0x00);
    std::vector<std::uint8_t> b = a;
    EXPECT_DOUBLE_EQ(SimilarityCalculator::computePhashSimilarity(a, b), 1.0);
    b[0] = 0xFF; // 8 of 64 bits differ
    EXPECT_DOUBLE_EQ(SimilarityCalculator::computePhashSimilarity(a, b), 1.0 - 8.0 / 64.0);
    EXPECT_DOUBLE_EQ(SimilarityCalculator::computePhashSimilarity(a, std::vector<std::uint8_t>(8, 0xFF)), 0.0);

    EXPECT_DOUBLE_EQ(SimilarityCalculator::computePhashSimilarity({}, a), 0.0);
    EXPECT_DOUBLE_EQ(SimilarityCalculator::computePhashSimilarity(a, {}), 0.0);
    EXPECT_DOUBLE_EQ(SimilarityCalculator::computePhashSimilarity(a, std::vector<std::uint8_t>(4, 0x00)), 0.0)
        << "hashes of different lengths never match";
}

TEST(SimilarityCalculatorTest, BytesToFloat32RoundTripsAndRefusesRaggedInput)
{
    const std::vector<float> values = {0.0f, -1.5f, 3.25f, 1e-3f};
    EXPECT_EQ(SimilarityCalculator::bytesToFloat32(toBytes(values)), values);
    EXPECT_TRUE(SimilarityCalculator::bytesToFloat32({}).empty());
    EXPECT_TRUE(SimilarityCalculator::bytesToFloat32({1, 2, 3, 4, 5}).empty()) << "not a whole number of floats";
}

TEST(SimilarityCalculatorTest, DotSimilarityIsClampedToTheCosineRange)
{
    const float big[2] = {3.0f, 4.0f};
    EXPECT_DOUBLE_EQ(SimilarityCalculator::dotSimilarity(big, big, 2), 1.0) << "un-normalised input cannot exceed 1";
    const float neg[2] = {-3.0f, -4.0f};
    EXPECT_DOUBLE_EQ(SimilarityCalculator::dotSimilarity(big, neg, 2), -1.0);
    EXPECT_DOUBLE_EQ(SimilarityCalculator::dotSimilarity(big, neg, 0), 0.0);
}

TEST(SimilarityCalculatorTest, DeserializeFeaturesReadsKeypointsAndDescriptors)
{
    std::vector<std::vector<float>> keypoints;
    std::vector<std::vector<std::uint8_t>> descriptors;
    ASSERT_TRUE(SimilarityCalculator::deserializeFeatures(featureBlob({{1, 2, 3}, {4, 5, 6}}), keypoints, descriptors));
    ASSERT_EQ(keypoints.size(), 2u);
    EXPECT_EQ(keypoints[1], (std::vector<float>{10.0f, 11.0f}));
    ASSERT_EQ(descriptors.size(), 2u);
    EXPECT_EQ(descriptors[0], (std::vector<std::uint8_t>{1, 2, 3}));
    EXPECT_EQ(descriptors[1], (std::vector<std::uint8_t>{4, 5, 6}));
}

TEST(SimilarityCalculatorTest, DeserializeFeaturesRefusesMalformedBlobs)
{
    std::vector<std::vector<float>> kp;
    std::vector<std::vector<std::uint8_t>> desc;
    EXPECT_FALSE(SimilarityCalculator::deserializeFeatures({1, 2, 3}, kp, desc)) << "shorter than the header";
    EXPECT_FALSE(SimilarityCalculator::deserializeFeatures(featureBlob({}), kp, desc)) << "no features";
    EXPECT_FALSE(SimilarityCalculator::deserializeFeatures(featureBlob({{1}}, 0), kp, desc)) << "keypoint dimension 0";
    EXPECT_FALSE(SimilarityCalculator::deserializeFeatures(featureBlob({{1}}, 11), kp, desc)) << "keypoint dimension too large";
    EXPECT_FALSE(SimilarityCalculator::deserializeFeatures(featureBlob({std::vector<std::uint8_t>(513, 0)}), kp, desc))
        << "descriptor too large";

    auto truncated = featureBlob({{1, 2, 3}, {4, 5, 6}});
    truncated.pop_back();
    EXPECT_FALSE(SimilarityCalculator::deserializeFeatures(truncated, kp, desc)) << "claims more data than it holds";

    // A count far beyond the sanity limit must be refused before any read.
    auto huge = featureBlob({{1}});
    const std::int32_t count = 10001;
    std::memcpy(huge.data(), &count, 4);
    EXPECT_FALSE(SimilarityCalculator::deserializeFeatures(huge, kp, desc));
    const std::int32_t negative = -1;
    std::memcpy(huge.data(), &negative, 4);
    EXPECT_FALSE(SimilarityCalculator::deserializeFeatures(huge, kp, desc));
}

TEST(SimilarityCalculatorTest, FeatureSimilarityCountsDistinctiveMatches)
{
    // Three well-separated descriptors: each one in A has an exact partner
    // in B and every other candidate is 8 or 16 bits away.
    const std::vector<std::vector<std::uint8_t>> set = {{0x00, 0x00}, {0xFF, 0x00}, {0xFF, 0xFF}};
    const auto blob = featureBlob(set);
    EXPECT_DOUBLE_EQ(SimilarityCalculator::computeFeatureSimilarity(blob, blob, "ORB"), 1.0);

    // Against a larger set the score is over the larger count.
    const auto larger = featureBlob({{0x00, 0x00}, {0xFF, 0x00}, {0xFF, 0xFF}, {0x0F, 0xF0}, {0xF0, 0x0F}, {0x00, 0xFF}});
    EXPECT_DOUBLE_EQ(SimilarityCalculator::computeFeatureSimilarity(blob, larger, "ORB"), 3.0 / 6.0);

    // Ambiguous: the best and second-best candidates are equally far, so
    // the ratio test rejects the match.
    const auto probe = featureBlob({{0x0F, 0x00}});
    const auto twins = featureBlob({{0x00, 0x00}, {0xFF, 0x00}});
    EXPECT_DOUBLE_EQ(SimilarityCalculator::computeFeatureSimilarity(probe, twins, "ORB"), 0.0);
}

TEST(SimilarityCalculatorTest, FeatureSimilarityHonoursTheMinimumAndRefusesBadInput)
{
    const auto blob = featureBlob({{0x00, 0x00}, {0xFF, 0x00}, {0xFF, 0xFF}});
    EXPECT_DOUBLE_EQ(SimilarityCalculator::computeFeatureSimilarity(blob, blob, "ORB", 0.75, 3), 1.0);
    EXPECT_DOUBLE_EQ(SimilarityCalculator::computeFeatureSimilarity(blob, blob, "ORB", 0.75, 4), 0.0)
        << "fewer good matches than required";

    EXPECT_DOUBLE_EQ(SimilarityCalculator::computeFeatureSimilarity({}, blob, "ORB"), 0.0);
    EXPECT_DOUBLE_EQ(SimilarityCalculator::computeFeatureSimilarity(blob, {}, "ORB"), 0.0);
    EXPECT_DOUBLE_EQ(SimilarityCalculator::computeFeatureSimilarity({1, 2, 3}, blob, "ORB"), 0.0);
    EXPECT_DOUBLE_EQ(SimilarityCalculator::computeFeatureSimilarity(blob, {1, 2, 3}, "ORB"), 0.0);
}
