#include "adjustments/chain_engine.hpp"
#include <atomic>
#include <Poco/Logger.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

namespace MediaDedup::Adjustments::ChainEngine
{
    namespace
    {
        Poco::Logger &log() { return Poco::Logger::get("ChainEngine"); }
    }

    // ---- PIPE-COMPILE-1 §2: the transfer functions

    double encodeValue(double x)
    {
        const double a = std::fabs(x);
        const double e = a <= 0.0031308 ? 12.92 * a : 1.055 * std::pow(a, 1.0 / 2.4) - 0.055;
        return x < 0 ? -e : e;
    }

    double linearValue(double v)
    {
        const double a = std::fabs(v);
        const double l = a <= 0.04045 ? a / 12.92 : std::pow((a + 0.055) / 1.055, 2.4);
        return v < 0 ? -l : l;
    }

    namespace
    {
        // E is read from a table over t = sqrt(x): in t the curve has no
        // steep start, so 8193 samples over x in 0..4 are within 2e-7.
        // L is smooth and read over v in 0..2.5 directly. Outside the
        // tables the exact function is used.
        constexpr int kTable = 8192;
        constexpr float kEncodeMaxT = 2.0f;  // x up to 4
        constexpr float kLinearMaxV = 2.5f;

        struct Tables
        {
            std::vector<float> encode, linear;
            Tables() : encode(kTable + 2), linear(kTable + 2)
            {
                for (int i = 0; i <= kTable + 1; ++i)
                {
                    const double t = static_cast<double>(i) * kEncodeMaxT / kTable;
                    encode[static_cast<size_t>(i)] = static_cast<float>(encodeValue(t * t));
                    const double v = static_cast<double>(i) * kLinearMaxV / kTable;
                    linear[static_cast<size_t>(i)] = static_cast<float>(linearValue(v));
                }
            }
        };
        const Tables &tables()
        {
            static const Tables t;
            return t;
        }

        template <typename Fn>
        void eachRow(cv::Mat &pixels, Fn fn)
        {
            if (pixels.empty())
                return;
            CV_Assert(pixels.depth() == CV_32F);
            const int width = pixels.cols * pixels.channels();
            cv::parallel_for_(cv::Range(0, pixels.rows), [&](const cv::Range &range) {
                for (int y = range.start; y < range.end; ++y)
                    fn(pixels.ptr<float>(y), width);
            });
        }
    }

    void toEncoded(cv::Mat &pixels)
    {
        const float *table = tables().encode.data();
        const float scale = kTable / kEncodeMaxT;
        eachRow(pixels, [=](float *p, int n) {
            for (int i = 0; i < n; ++i)
            {
                const float x = p[i];
                const float a = std::fabs(x);
                float e;
                if (a < 4.0f)
                {
                    const float pos = std::sqrt(a) * scale;
                    const int k = static_cast<int>(pos);
                    e = table[k] + (table[k + 1] - table[k]) * (pos - static_cast<float>(k));
                }
                else if (a == a) // not NaN
                    e = static_cast<float>(encodeValue(a));
                else
                    e = 0.0f;
                p[i] = x < 0 ? -e : e;
            }
        });
    }

    void toLinear(cv::Mat &pixels)
    {
        const float *table = tables().linear.data();
        const float scale = kTable / kLinearMaxV;
        eachRow(pixels, [=](float *p, int n) {
            for (int i = 0; i < n; ++i)
            {
                const float v = p[i];
                const float a = std::fabs(v);
                float l;
                if (a < kLinearMaxV)
                {
                    const float pos = a * scale;
                    const int k = static_cast<int>(pos);
                    l = table[k] + (table[k + 1] - table[k]) * (pos - static_cast<float>(k));
                }
                else if (a == a)
                    l = static_cast<float>(linearValue(a));
                else
                    l = 0.0f;
                p[i] = v < 0 ? -l : l;
            }
        });
    }

    void ensure(Frame &frame, Frame::Domain domain)
    {
        if (frame.domain == domain)
            return;
        if (!frame.pixels.empty())
        {
            if (domain == Frame::Domain::Encoded)
                toEncoded(frame.pixels);
            else
                toLinear(frame.pixels);
        }
        frame.domain = domain;
    }

    size_t guard(Frame &frame, bool count)
    {
        if (frame.pixels.empty() || frame.pixels.depth() != CV_32F)
            return 0;
        const bool encoded = frame.domain == Frame::Domain::Encoded;
        const float lo = encoded ? static_cast<float>(encodeValue(kGuardLow)) : kGuardLow;
        const float hi = encoded ? static_cast<float>(encodeValue(kGuardHigh)) : kGuardHigh;
        std::atomic<size_t> changed{0};
        eachRow(frame.pixels, [&](float *p, int n) {
            size_t local = 0;
            for (int i = 0; i < n; ++i)
            {
                const float v = p[i];
                // One comparison passes every ordinary value; a NaN fails both.
                if (v >= lo && v <= hi)
                    continue;
                p[i] = v != v ? 0.0f : (v < lo ? lo : hi);
                ++local;
            }
            if (count && local)
                changed += local;
        });
        return changed;
    }

    namespace
    {
        std::atomic<bool> g_linear_input{true};
    }
    void setLinearInputForTests(bool linear) { g_linear_input = linear; }

    Frame fromBgr8(const cv::Mat &bgr8, Frame::Domain domain)
    {
        if (!g_linear_input)
            domain = Frame::Domain::Encoded;
        Frame f;
        f.domain = domain;
        if (bgr8.empty())
            return f;
        cv::Mat src = bgr8;
        if (src.channels() == 1)
            cv::cvtColor(src, src, cv::COLOR_GRAY2BGR);
        else if (src.channels() == 4)
            cv::cvtColor(src, src, cv::COLOR_BGRA2BGR);
        if (src.depth() == CV_16U)
        {
            src.convertTo(f.pixels, CV_32FC3, 1.0 / 65535.0);
            if (domain == Frame::Domain::Linear)
                toLinear(f.pixels);
        }
        else if (domain == Frame::Domain::Linear)
        {
            // Eight bits: each of the 256 values has one exact linear value.
            static const cv::Mat lut = [] {
                cv::Mat t(1, 256, CV_32F);
                for (int i = 0; i < 256; ++i)
                    t.at<float>(0, i) = static_cast<float>(linearValue(i / 255.0));
                return t;
            }();
            cv::LUT(src, lut, f.pixels);
        }
        else
            src.convertTo(f.pixels, CV_32FC3, 1.0 / 255.0);
        f.resetAffine();
        return f;
    }

    cv::Mat toBgr8(const Frame &frame)
    {
        cv::Mat out;
        if (frame.empty())
            return out;
        // PIPE-COMPILE-1 §2, out: clip, encode, round to nearest. The
        // conversion saturates, which is the one clip; an odd E keeps a
        // value below black below it.
        if (frame.domain == Frame::Domain::Linear)
        {
            cv::Mat encoded = frame.pixels.clone();
            toEncoded(encoded);
            encoded.convertTo(out, CV_8UC3, 255.0);
        }
        else
            frame.pixels.convertTo(out, CV_8UC3, 255.0); // rounds and saturates
        return out;
    }

    cv::Mat decodeBgr8(const std::string &path, int max_side)
    {
        try
        {
            cv::Mat img;
            if (max_side > 0)
            {
                // libjpeg's scaled decode is far cheaper than a full decode
                // plus a resize; take it when the result still covers the
                // working size.
                img = cv::imread(path, cv::IMREAD_REDUCED_COLOR_2);
                if (!img.empty() && std::max(img.rows, img.cols) < max_side)
                    img = cv::Mat();
            }
            if (img.empty())
                img = cv::imread(path, cv::IMREAD_COLOR);
            return img;
        }
        catch (const std::exception &e)
        {
            log().warning("decode failed for %s: %s", path, std::string(e.what()));
            return {};
        }
    }

    cv::Mat decodeBgr8(const std::vector<uint8_t> &encoded)
    {
        try
        {
            return cv::imdecode(encoded, cv::IMREAD_COLOR);
        }
        catch (const std::exception &e)
        {
            log().warning("decode of in-memory image failed: %s", std::string(e.what()));
            return {};
        }
    }

    double workingScale(const RenderPlan &plan, Size base, int target)
    {
        if (target <= 0 || base.width <= 0 || base.height <= 0)
            return 1.0;
        Size out = plan.displaySize(base);
        double longest = std::max(out.width, out.height);
        if (longest <= target)
            return 1.0;
        return static_cast<double>(target) / longest;
    }

    void scaleFrame(Frame &frame, double scale)
    {
        if (frame.empty() || scale <= 0 || std::fabs(scale - 1.0) < 1e-9)
            return;
        int nw = std::max(1, static_cast<int>(std::lround(frame.width() * scale)));
        int nh = std::max(1, static_cast<int>(std::lround(frame.height() * scale)));
        if (nw == frame.width() && nh == frame.height())
            return;
        // PIPE-COMPILE-1 §4: resampled on linear values (averaging light,
        // not its encoding: an edge between dark and bright keeps its
        // weight when shrunk). The frame's pixels may be shared with a
        // cache, so they are never converted where they lie.
        cv::Mat source = frame.pixels;
        if (frame.domain == Frame::Domain::Encoded && frame.pixels.depth() == CV_32F)
        {
            source = frame.pixels.clone();
            toLinear(source);
            frame.domain = Frame::Domain::Linear;
        }
        cv::Mat out;
        // §7: area when shrinking by more than 2 (every source pixel
        // counts once), else Lanczos-4.
        cv::resize(source, out, cv::Size(nw, nh), 0, 0, scale < 0.5 ? cv::INTER_AREA : cv::INTER_LANCZOS4);
        double sx = static_cast<double>(nw) / frame.width(), sy = static_cast<double>(nh) / frame.height();
        frame.pixels = out;
        frame.composeAffine(cv::Matx23d(sx, 0, 0, 0, sy, 0));
    }

    void fitFrame(Frame &frame, int max_side)
    {
        if (frame.empty() || max_side <= 0)
            return;
        int longest = std::max(frame.width(), frame.height());
        if (longest <= max_side)
            return;
        scaleFrame(frame, static_cast<double>(max_side) / longest);
    }

    cv::Mat gaussianBlur(const cv::Mat &pixels, double sigma_px)
    {
        cv::Mat out;
        if (pixels.empty() || sigma_px <= 0)
            return pixels.clone();
        if (sigma_px <= 4.0)
        {
            cv::GaussianBlur(pixels, out, cv::Size(0, 0), sigma_px, sigma_px, cv::BORDER_REFLECT);
            return out;
        }
        double factor = sigma_px / 2.0; // blur at sigma 2 on the reduced level
        int w = std::max(1, static_cast<int>(std::lround(pixels.cols / factor)));
        int h = std::max(1, static_cast<int>(std::lround(pixels.rows / factor)));
        cv::Mat small, blurred;
        cv::resize(pixels, small, cv::Size(w, h), 0, 0, cv::INTER_AREA);
        cv::GaussianBlur(small, blurred, cv::Size(0, 0), 2.0, 2.0, cv::BORDER_REFLECT);
        cv::resize(blurred, out, pixels.size(), 0, 0, cv::INTER_LINEAR);
        return out;
    }

    std::vector<uint8_t> encodeJpeg(const Frame &frame, int quality)
    {
        std::vector<uint8_t> out;
        if (frame.empty())
            return out;
        try
        {
            cv::Mat bgr8 = toBgr8(frame);
            if (!cv::imencode(".jpg", bgr8, out, {cv::IMWRITE_JPEG_QUALITY, std::clamp(quality, 1, 100)}))
                out.clear();
        }
        catch (const std::exception &e)
        {
            log().error("JPEG encode failed: %s", std::string(e.what()));
            out.clear();
        }
        return out;
    }

    bool renderToJpeg(const cv::Mat &base_bgr8, const RenderPlan &plan, int target, int quality,
                      std::vector<uint8_t> &jpeg_out, int *out_width, int *out_height,
                      const RenderPlan::RenderOptions &options)
    {
        if (base_bgr8.empty())
        {
            log().error("renderToJpeg: empty base image");
            return false;
        }
        Frame frame = fromBgr8(base_bgr8);
        double scale = workingScale(plan, frame.size(), target);
        scaleFrame(frame, scale);
        plan.render(frame, 0, nullptr, options);
        if (target > 0)
            fitFrame(frame, target);
        jpeg_out = encodeJpeg(frame, quality);
        if (jpeg_out.empty())
            return false;
        if (out_width)
            *out_width = frame.width();
        if (out_height)
            *out_height = frame.height();
        return true;
    }
}
