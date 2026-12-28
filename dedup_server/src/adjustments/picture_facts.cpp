#include "adjustments/picture_facts.hpp"
#include <algorithm>
#include <cmath>
#include <opencv2/imgproc.hpp>

namespace MediaDedup::Adjustments
{
    namespace
    {
        double clamp01(double v) { return std::min(1.0, std::max(0.0, v)); }

        // The q-quantile with linear interpolation between the two nearest
        // ranks (position q·(n − 1)). Reorders `v`.
        double quantile(std::vector<float> &v, double q)
        {
            if (v.empty())
                return 0.0;
            const double position = q * static_cast<double>(v.size() - 1);
            const size_t lower = static_cast<size_t>(std::floor(position));
            std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(lower), v.end());
            const double a = v[lower];
            if (lower + 1 >= v.size())
                return a;
            const double b = *std::min_element(v.begin() + static_cast<std::ptrdiff_t>(lower) + 1, v.end());
            return a + (position - static_cast<double>(lower)) * (b - a);
        }

        cv::Mat gradient(const cv::Mat &luma, double sigma)
        {
            cv::Mat smooth, gx, gy, magnitude;
            cv::GaussianBlur(luma, smooth, cv::Size(0, 0), sigma, sigma, cv::BORDER_REPLICATE);
            cv::Sobel(smooth, gx, CV_32F, 1, 0, 3, 1.0 / 8.0, 0, cv::BORDER_REPLICATE);
            cv::Sobel(smooth, gy, CV_32F, 0, 1, 3, 1.0 / 8.0, 0, cv::BORDER_REPLICATE);
            cv::magnitude(gx, gy, magnitude);
            return magnitude;
        }
    }

    const std::vector<std::string> &PictureFacts::paths()
    {
        static const std::vector<std::string> all = [] {
            std::vector<std::string> v = {kSharpness, kSky, kPeople, kSubject};
            v.insert(v.end(), readingPaths().begin(), readingPaths().end());
            v.insert(v.end(), kindPaths().begin(), kindPaths().end());
            return v;
        }();
        return all;
    }

    const std::vector<std::string> &PictureFacts::readingPaths()
    {
        static const std::vector<std::string> all = {kHaze,        kRange,          kTilt,     kSkyBrightness, kSkyHighlights,
                                                     kGroundBrightness, kSubjectBrightness, kSkin, kSkinBrightness};
        return all;
    }

    const std::vector<std::string> &PictureFacts::kindPaths()
    {
        static const std::vector<std::string> all = [] {
            std::vector<std::string> v;
            for (const auto &kind : SceneKinds::catalogue())
                v.push_back(SceneKinds::pathOf(kind.id));
            return v;
        }();
        return all;
    }

    bool PictureFacts::isBool(const std::string &path)
    {
        const auto &kinds = kindPaths();
        return std::find(kinds.begin(), kinds.end(), path) != kinds.end();
    }

    bool PictureFacts::isCostly(const std::string &path)
    {
        const auto &all = paths();
        return std::find(all.begin(), all.end(), path) != all.end();
    }

    std::optional<double> PictureFacts::edgeWidth(const cv::Mat &bgr8)
    {
        if (bgr8.empty() || bgr8.type() != CV_8UC3)
            return std::nullopt;
        cv::Mat picture = bgr8;
        const int original_long = std::max(bgr8.cols, bgr8.rows);
        if (original_long > kSharpnessSide)
        {
            const double k = static_cast<double>(kSharpnessSide) / original_long;
            cv::resize(bgr8, picture,
                       cv::Size(std::max(1, static_cast<int>(std::lround(bgr8.cols * k))),
                                std::max(1, static_cast<int>(std::lround(bgr8.rows * k)))),
                       0, 0, cv::INTER_AREA);
        }
        cv::Mat grey, luma;
        cv::cvtColor(picture, grey, cv::COLOR_BGR2GRAY);
        grey.convertTo(luma, CV_32F);
        const cv::Mat fine = gradient(luma, kFineSigma), coarse = gradient(luma, kCoarseSigma);

        const int long_side = std::max(luma.cols, luma.rows);
        const int tile = std::max(32, long_side / kTilesAcross);
        std::vector<float> widths;
        std::vector<float> values;
        for (int y = 0; y < luma.rows - tile / 2; y += tile)
            for (int x = 0; x < luma.cols - tile / 2; x += tile)
            {
                const cv::Rect area(x, y, std::min(tile, luma.cols - x), std::min(tile, luma.rows - y));
                if (area.width < 16 || area.height < 16)
                    continue;
                const cv::Mat c = coarse(area), f = fine(area);
                values.assign(static_cast<size_t>(area.area()), 0.0f);
                size_t n = 0;
                for (int r = 0; r < c.rows; ++r)
                {
                    const float *row = c.ptr<float>(r);
                    for (int col = 0; col < c.cols; ++col)
                        values[n++] = row[col];
                }
                const double threshold = quantile(values, 1.0 - kEdgeShare);
                if (threshold < kMinEdge)
                    continue;
                double sum_fine = 0, sum_coarse = 0;
                for (int r = 0; r < c.rows; ++r)
                {
                    const float *cr = c.ptr<float>(r);
                    const float *fr = f.ptr<float>(r);
                    for (int col = 0; col < c.cols; ++col)
                        if (cr[col] >= threshold)
                        {
                            sum_fine += fr[col];
                            sum_coarse += cr[col];
                        }
                }
                if (sum_coarse <= 0)
                    continue;
                const double ratio = std::max(sum_fine / sum_coarse, 1.0001);
                const double squared = (kCoarseSigma * kCoarseSigma - ratio * ratio * kFineSigma * kFineSigma) /
                                       (ratio * ratio - 1.0);
                widths.push_back(static_cast<float>(std::sqrt(std::max(squared, 0.0))));
            }
        if (widths.empty())
            return std::nullopt;
        double width = quantile(widths, kSharpestShare);
        if (long_side < kSharpnessSide)
            width *= static_cast<double>(kSharpnessSide) / long_side;
        return width;
    }

    double PictureFacts::sharpnessOf(double edge_width)
    {
        return clamp01((4.0 - edge_width) / 3.0);
    }

    std::optional<double> PictureFacts::sharpness(const cv::Mat &bgr8)
    {
        const auto width = edgeWidth(bgr8);
        if (!width)
            return std::nullopt;
        return sharpnessOf(*width);
    }

    double PictureFacts::share(const cv::Mat &coverage, double threshold)
    {
        if (coverage.empty() || coverage.type() != CV_32FC1)
            return 0.0;
        return static_cast<double>(cv::countNonZero(coverage >= static_cast<float>(threshold))) /
               static_cast<double>(coverage.total());
    }

    FactService &FactService::instance()
    {
        static FactService service;
        return service;
    }

    void FactService::configure(BaseLoader loader, std::map<std::string, Source> sources, Provisional provisional,
                                std::vector<Bundle> bundles)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        loader_ = std::move(loader);
        sources_ = std::move(sources);
        bundles_ = std::move(bundles);
        provisional_ = std::move(provisional);
        cache_.clear();
        measured_ = 0;
    }

    void FactService::reset()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        loader_ = nullptr;
        provisional_ = nullptr;
        sources_.clear();
        cache_.clear();
        measured_ = 0;
    }

    void FactService::forget(const std::string &file_path)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cache_.erase(file_path);
    }

    int FactService::measured() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return measured_;
    }

    std::map<std::string, double> FactService::forFile(const std::string &file_path, const std::vector<std::string> &wanted)
    {
        std::map<std::string, double> out;
        if (file_path.empty() || wanted.empty())
            return out;
        BaseLoader loader;
        Provisional provisional;
        std::vector<std::pair<std::string, Source>> todo;
        std::vector<Bundle> together; // the bundles that have a wanted path to answer
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto known = cache_.find(file_path);
            for (const std::string &path : wanted)
            {
                if (known != cache_.end())
                {
                    const auto value = known->second.find(path);
                    if (value != known->second.end())
                    {
                        if (value->second)
                            out[path] = *value->second;
                        continue;
                    }
                }
                const auto source = sources_.find(path);
                if (source != sources_.end() && source->second.measure)
                {
                    todo.emplace_back(path, source->second);
                    continue;
                }
                for (const Bundle &bundle : bundles_)
                    if (bundle.measure && std::find(bundle.paths.begin(), bundle.paths.end(), path) != bundle.paths.end() &&
                        std::none_of(together.begin(), together.end(), [&](const Bundle &b) { return b.paths == bundle.paths; }))
                        together.push_back(bundle);
            }
            loader = loader_;
            provisional = provisional_;
        }
        if ((todo.empty() || !loader) && together.empty())
            return out;
        // Asked before the decode, as the signals do: a base that turns
        // real meanwhile is measured again next time.
        const bool stand_in = provisional && provisional(file_path);
        std::map<int, cv::Mat> bases; // one decode per size
        std::map<std::string, std::optional<double>> fresh;
        for (const Bundle &bundle : together)
        {
            const auto values = bundle.measure(file_path);
            if (!values)
                continue; // nothing to say yet
            for (const std::string &path : bundle.paths)
            {
                const auto value = values->find(path);
                fresh[path] = value == values->end() ? std::nullopt : std::optional<double>(value->second);
                if (value != values->end() && std::find(wanted.begin(), wanted.end(), path) != wanted.end())
                    out[path] = value->second;
            }
        }
        for (const auto &[path, source] : todo)
        {
            if (!loader)
                break;
            auto base = bases.find(source.max_side);
            if (base == bases.end())
            {
                Size full;
                cv::Mat decoded = loader(file_path, source.max_side, full);
                if (!decoded.empty() && source.max_side > 0 && std::max(decoded.cols, decoded.rows) > source.max_side)
                {
                    const double k = static_cast<double>(source.max_side) / std::max(decoded.cols, decoded.rows);
                    cv::resize(decoded, decoded, cv::Size(), k, k, cv::INTER_AREA);
                }
                base = bases.emplace(source.max_side, decoded).first;
            }
            if (base->second.empty())
                continue; // unreadable now; it may be readable later
            const std::optional<double> value = source.measure(base->second);
            fresh[path] = value;
            if (value)
                out[path] = *value;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        measured_ += static_cast<int>(fresh.size());
        if (!stand_in && !fresh.empty())
        {
            if (cache_.size() >= kCacheEntries)
                cache_.clear();
            auto &entry = cache_[file_path];
            for (auto &kv : fresh)
                entry[kv.first] = kv.second;
        }
        return out;
    }

    // ---- AUTO-2: scene kinds ---------------------------------------------

    const std::vector<SceneKinds::Kind> &SceneKinds::catalogue()
    {
        static const std::vector<Kind> kinds = {
            // The margins were set on 211 of the owner's photographs
            // (2026-12-28): the one sunset read 0.015 and the next picture
            // -0.014; the one night scene 0.039 and the next 0.008; the
            // rooms under lamps 0.037 to 0.062 and a lit zoo enclosure
            // 0.031. The set has no fog and no snow: those two margins are
            // set above everything in it (0.035 and 0.003) and are not
            // proven on a picture of either.
            {"sunset", "a photo of a sunset or sunrise, the sky orange and red", "a photo taken in the middle of the day", 0.005},
            {"night", "a photo taken at night", "a photo taken in daylight", 0.02},
            {"fog", "a photo of fog or mist", "a photo taken on a clear day", 0.045},
            {"snow", "a photo of snow covering the ground", "a photo of a place without snow", 0.03},
            {"indoor", "a photo taken indoors under warm lamp light", "a photo taken outdoors in daylight", 0.03},
        };
        return kinds;
    }

    std::map<std::string, double> SceneKinds::scores(const std::vector<float> &image, const std::vector<std::vector<float>> &texts)
    {
        std::map<std::string, double> out;
        const auto &kinds = catalogue();
        if (image.empty() || texts.size() != kinds.size() * 2)
            return out;
        auto cosine = [&](const std::vector<float> &t) {
            if (t.size() != image.size())
                return 0.0;
            double sum = 0;
            for (size_t i = 0; i < t.size(); ++i)
                sum += static_cast<double>(t[i]) * image[i];
            return sum;
        };
        for (size_t k = 0; k < kinds.size(); ++k)
            out[kinds[k].id] = cosine(texts[2 * k]) - cosine(texts[2 * k + 1]) - kinds[k].margin;
        return out;
    }

    std::vector<std::string> SceneKinds::holding(const std::map<std::string, double> &scores)
    {
        std::vector<std::string> out;
        for (const auto &kind : catalogue())
        {
            auto it = scores.find(kind.id);
            if (it != scores.end() && it->second >= 0)
                out.push_back(kind.id);
        }
        return out;
    }

    SceneKindService &SceneKindService::instance()
    {
        static SceneKindService service;
        return service;
    }

    void SceneKindService::configure(ImageEmbedding image, TextEmbedding text)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        image_ = std::move(image);
        text_ = std::move(text);
        texts_.clear();
        texts_failed_ = false;
        cache_.clear();
    }

    void SceneKindService::reset() { configure(nullptr, nullptr); }

    void SceneKindService::forget(const std::string &file_path)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cache_.erase(file_path);
    }

    std::map<std::string, double> SceneKindService::scoresFor(const std::string &file_path)
    {
        ImageEmbedding image;
        std::vector<std::vector<float>> texts;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto it = cache_.find(file_path);
            if (it != cache_.end())
                return it->second;
            if (!image_ || !text_ || texts_failed_)
                return {};
            if (texts_.empty())
            {
                // (Under the lock: the texts are embedded once.)
                std::vector<std::vector<float>> made;
                for (const auto &kind : SceneKinds::catalogue())
                    for (const char *text : {kind.is, kind.is_not})
                    {
                        std::vector<float> e;
                        if (!text_(text, e) || e.empty())
                        {
                            texts_failed_ = true;
                            return {};
                        }
                        made.push_back(std::move(e));
                    }
                texts_ = std::move(made);
            }
            image = image_;
            texts = texts_;
        }
        std::vector<float> embedding;
        if (!image(file_path, embedding) || embedding.empty())
            return {};
        std::map<std::string, double> scores = SceneKinds::scores(embedding, texts);
        std::lock_guard<std::mutex> lock(mutex_);
        if (cache_.size() >= kCacheEntries)
            cache_.clear();
        cache_[file_path] = scores;
        return scores;
    }
}
