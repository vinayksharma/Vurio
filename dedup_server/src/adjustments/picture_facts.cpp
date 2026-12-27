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
        static const std::vector<std::string> all = {kSharpness, kSky, kPeople, kSubject};
        return all;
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

    void FactService::configure(BaseLoader loader, std::map<std::string, Source> sources, Provisional provisional)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        loader_ = std::move(loader);
        sources_ = std::move(sources);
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
                    todo.emplace_back(path, source->second);
            }
            loader = loader_;
            provisional = provisional_;
        }
        if (todo.empty() || !loader)
            return out;
        // Asked before the decode, as the signals do: a base that turns
        // real meanwhile is measured again next time.
        const bool stand_in = provisional && provisional(file_path);
        std::map<int, cv::Mat> bases; // one decode per size
        std::map<std::string, std::optional<double>> fresh;
        for (const auto &[path, source] : todo)
        {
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
}
