#include "adjustments/auto_enhance.hpp"
#include "adjustments/picture_facts.hpp"
#include "adjustments/adjustment_document.hpp"
#include "adjustments/adjustment_geometry.hpp"
#include "adjustments/drivers.hpp"
#include "adjustments/lens_profiles.hpp"
#include "adjustments/mask_service.hpp"
#include "adjustments/tools/lens_tool.hpp"
#include "adjustments/chain_engine.hpp"
#include "adjustments/recipe_store.hpp"
#include "adjustments/render_plan.hpp"
#include "adjustments/scene_signals.hpp"
#include "adjustments/tool_registry.hpp"
#include <algorithm>
#include <cmath>
#include <mutex>
#include <opencv2/imgproc.hpp>
#include <vector>

namespace MediaDedup::Adjustments
{
    namespace
    {
        std::mutex g_mutex;
        AutoEnhance::BaseLoader g_loader;
        AutoEnhance::Prepare g_prepare;
        AutoEnhance::KindsFor g_kinds;

        // The thresholds, tuned on the owner's exported photographs and
        // RAW files (docs: TODO.md, AUTO-1). Saturation here is
        // (max - min) / max of a pixel's channels, on encoded values.
        constexpr double kGreySaturation = 0.15; // below: grey enough to show a cast
        constexpr double kGreyShare = 0.06;      // of the picture, for greys to be trusted
        constexpr double kDullSaturation = 0.3;  // below: dull; may be grey under a strong cast
        constexpr double kDullShare = 0.1;
        constexpr double kLeafyShare = 0.25;     // green things over this share: a green subject
        constexpr double kOffAxis = 0.6;         // tint over this part of temperature: not light
        constexpr double kLeastCast = 0.04;      // a smaller correction is not worth a step
        constexpr double kBlackShare = 0.85;     // of the way to the darkest part
        constexpr double kBlackMost = 0.12;
        constexpr double kDarkMedian = 0.38;     // a median under this is lifted
        constexpr double kBrightMedian = 0.75;   // one over this is eased
        constexpr double kFlatSpread = 0.15;     // luma deviation under this is flat
        constexpr double kOrdinarySpread = 0.18;
        constexpr double kWeakColour = 0.11;     // mean saturation under this is pale
        constexpr double kOrdinaryColour = 0.13;
        constexpr double kHeavyColour = 0.45;
        constexpr double kOneHue = 0.025;        // colour varying less than this: monochrome
        constexpr double kBlackFrame = 0.1;      // brightest part under this: nothing to enhance

        double round3(double v) { return std::round(v * 1000.0) / 1000.0; }
        double round2(double v) { return std::round(v * 100.0) / 100.0; }

        // BT.709 luma, the maximum and the minimum channel of a float BGR picture.
        struct Planes
        {
            cv::Mat luma, high, low;
        };
        Planes planesOf(const cv::Mat &bgr)
        {
            std::vector<cv::Mat> c;
            cv::split(bgr, c);
            Planes p;
            p.luma = 0.0722f * c[0] + 0.7152f * c[1] + 0.2126f * c[2];
            cv::max(c[0], c[1], p.high);
            cv::max(p.high, c[2], p.high);
            cv::min(c[0], c[1], p.low);
            cv::min(p.low, c[2], p.low);
            return p;
        }

        // The value below which `fraction` of a [0,1] plane lies, counting
        // only the pixels of `mask` (all of them when it is empty).
        double percentile(const cv::Mat &plane, double fraction, const cv::Mat &mask = cv::Mat())
        {
            const int bins = 1024;
            int channels[] = {0};
            int size[] = {bins};
            float range[] = {0.0f, 1.0f + 1e-6f};
            const float *ranges[] = {range};
            cv::Mat hist;
            cv::calcHist(&plane, 1, channels, mask, hist, 1, size, ranges);
            const double counted = mask.empty() ? static_cast<double>(plane.total()) : static_cast<double>(cv::countNonZero(mask));
            const double want = fraction * counted;
            double seen = 0;
            for (int i = 0; i < bins; ++i)
            {
                seen += hist.at<float>(i);
                if (seen >= want)
                    return static_cast<double>(i) / (bins - 1);
            }
            return 1.0;
        }

        // The part of the picture that is a picture: everything but pure
        // black. A scan's border, a panorama's unfilled corners or a
        // letterbox would otherwise pass for deep shadow and have the rest
        // brightened to make up for it.
        cv::Mat litOf(const Planes &p)
        {
            return p.high > 2.5f / 255.0f;
        }

        // One hue all over: a black-and-white picture, toned or not. Its
        // colour is the photographer's (sepia, selenium, a cold print),
        // not a cast and not weak colour. Told by how little the colour
        // differs from pixel to pixel, whatever it is.
        bool monochrome(const cv::Mat &bgr, const Planes &p)
        {
            const cv::Mat mask = (p.luma > 0.1f) & (p.luma < 0.9f);
            if (cv::countNonZero(mask) < 0.02 * static_cast<double>(bgr.total()))
                return true;
            std::vector<cv::Mat> c;
            cv::split(bgr, c);
            cv::Mat floor = cv::max(p.luma, 0.05f), red, blue;
            cv::divide(c[2] - c[1], floor, red);
            cv::divide(c[0] - c[1], floor, blue);
            cv::Scalar mean, red_dev, blue_dev;
            cv::meanStdDev(red, mean, red_dev, mask);
            cv::meanStdDev(blue, mean, blue_dev, mask);
            return red_dev[0] < kOneHue && blue_dev[0] < kOneHue;
        }

        // The tool's own params with `values` written over its defaults.
        nlohmann::json paramsFor(const AdjustmentTool &tool, const std::vector<std::pair<std::string, double>> &values)
        {
            nlohmann::json params = tool.serialize(*tool.defaultState());
            for (const auto &v : values)
                params[v.first] = v.second;
            return params;
        }

        // Add the node to `chain` and apply it to `frame`, so what is
        // measured next is the picture this node leaves. A node the tool
        // refuses (it should not) is left out.
        void take(nlohmann::json &chain, Frame &frame, const std::string &tool_id,
                  const std::vector<std::pair<std::string, double>> &values, bool apply_now = true)
        {
            const AdjustmentTool *tool = ToolRegistry::instance().find(tool_id);
            if (!tool)
                return;
            nlohmann::json params = paramsFor(*tool, values);
            std::string error;
            auto state = tool->parse(params, error);
            if (!state || tool->isIdentity(*state))
                return;
            if (apply_now)
            {
                RenderContext ctx;
                ctx.pixel_scale = frame.pixelScale();
                tool->apply(*state, frame, ctx);
                // What is measured next is measured on encoded values.
                ChainEngine::ensure(frame, Frame::Domain::Encoded);
            }
            chain.push_back({{"tool", tool_id}, {"params", params}});
        }

        // ---- the steps -------------------------------------------------

        // The temperature and tint that would make the mean of `mask` grey.
        bool castOf(const cv::Mat &bgr, const cv::Mat &mask, double enough, double &temperature, double &tint)
        {
            const AdjustmentTool *tool = ToolRegistry::instance().find("white_balance");
            if (!tool || cv::countNonZero(mask) < enough)
                return false;
            const cv::Scalar mean = cv::mean(bgr, mask); // B, G, R
            std::vector<std::pair<std::string, double>> values;
            std::string note, error;
            if (!tool->pick({mean[2], mean[1], mean[0]}, values, note, error))
                return false;
            temperature = tint = 0;
            for (const auto &v : values)
                (v.first == "temperature" ? temperature : tint) = v.second;
            return true;
        }

        // A colour cast. Tuned on the owner's photographs (2026-12-27),
        // where the first version turned every lawn brown and every pond
        // purple: dull green is what grass and leaves are, and it had been
        // read as grey under green light.
        //
        // What is trusted, most first:
        //  1. Pixels that are grey or close to it (rock, fur, cloud,
        //     concrete), when there are enough. Their average says what the
        //     light did to grey, and most of that is removed.
        //  2. Failing those, pixels that are merely dull, and only when
        //     their average leans along the blue-amber axis, the way light
        //     does. A lean to green or magenta is the subject's colour.
        //  3. Failing those (a sunset, tungsten light) there is only the
        //     average of everything, which a coloured subject skews as much
        //     as the light does. Then only the blue-amber axis is touched,
        //     only when the dark and the bright halves of the picture lean
        //     the same way (light colours every tone; a subject seldom
        //     does), and only by a little.
        // In a picture that is largely green things, green is never
        // taken out, and steps 2 and 3 are not tried at all.
        // `keep`: how much of the cast along the blue-amber axis is left
        // in (0 none; a room under lamps keeps half of its warmth).
        void whiteBalance(nlohmann::json &chain, Frame &frame, double keep = 0.0)
        {
            const Planes p = planesOf(frame.pixels);
            const cv::Mat lit = litOf(p);
            const double total = static_cast<double>(cv::countNonZero(lit));
            if (total < 1)
                return;
            const cv::Mat usable = lit & (p.luma > 0.15f) & (p.luma < 0.85f) & (p.high < 0.98f);
            cv::Mat sat;
            cv::divide(p.high - p.low, cv::max(p.high, 1e-3f), sat);
            std::vector<cv::Mat> c;
            cv::split(frame.pixels, c);
            const cv::Mat green = usable & (sat >= kGreySaturation) & (c[1] > c[0]) & (c[1] > c[2]);
            const bool leafy = cv::countNonZero(green) >= kLeafyShare * total;

            double temperature = 0, tint = 0;
            if (castOf(frame.pixels, usable & (sat < kGreySaturation), kGreyShare * total, temperature, tint))
            {
                temperature = std::clamp(temperature * 0.85, -0.5, 0.5);
                tint = std::clamp(tint * 0.6, -0.2, 0.2);
            }
            else if (leafy)
                return;
            else if (castOf(frame.pixels, usable & (sat < kDullSaturation), kDullShare * total, temperature, tint))
            {
                if (std::abs(tint) > kOffAxis * std::abs(temperature))
                    return;
                // PIPE-COMPILE-1 §8: the gains act on light, where the same
                // cast is about 2.2 times the slider it was on encoded
                // values; the limits moved with it (0.3 before).
                temperature = std::clamp(temperature * 0.85, -0.66, 0.66);
                tint = std::clamp(tint * 0.85, -0.3, 0.3);
            }
            else
            {
                const float middle = static_cast<float>(percentile(p.luma, 0.5, lit));
                double dark_t = 0, bright_t = 0, whole_tint = 0, unused = 0;
                if (!castOf(frame.pixels, usable & (p.luma < middle), 0.01 * total, dark_t, unused) ||
                    !castOf(frame.pixels, usable & (p.luma >= middle), 0.01 * total, bright_t, unused) ||
                    !castOf(frame.pixels, usable, 0.01 * total, temperature, whole_tint))
                    return;
                if (dark_t * bright_t <= 0 || std::min(std::abs(dark_t), std::abs(bright_t)) < 0.22)
                    return;
                if (std::abs(whole_tint) > kOffAxis * std::abs(temperature))
                    return;
                temperature = std::clamp(temperature * 0.35, -0.26, 0.26);
                tint = 0;
            }
            if (leafy && tint > 0)
                tint = 0;
            temperature *= 1.0 - keep;
            temperature = round2(temperature);
            tint = round2(tint);
            if (std::abs(temperature) >= kLeastCast || std::abs(tint) >= kLeastCast)
                take(chain, frame, "white_balance", {{"temperature", temperature}, {"tint", tint}});
        }

        // Black point, white point and midtones in one Levels node.
        //
        // The ends are the picture's own darkest and brightest half
        // percent, within bounds. Black goes most of the way to the
        // darkest part and never above 0.12, so haze is cut and fog stays
        // fog. White never goes below 0.4: a picture whose brightest part
        // is darker than that is not simply underexposed.
        //
        // The midtone first undoes what the black point did to the middle
        // of the picture. Beyond that it moves only when the picture is plainly dark or
        // plainly bright (on the owner's photographs the first version,
        // which pulled every median towards mid-grey, darkened skies and
        // every airy picture): a dark one is lifted six tenths of the way
        // to the lower edge of ordinary; only a very bright one is eased, and
        // by less (a portrait against a white wall is bright because the
        // wall is).
        // Returns how much the step stretches the tones (1 = not at all):
        // noise is stretched with them.
        double levels(nlohmann::json &chain, Frame &frame, bool keep_dark = false)
        {
            const Planes p = planesOf(frame.pixels);
            const cv::Mat lit = litOf(p);
            // Levels maps each channel alone, so a black point taken from
            // luma would crush the weak channel of every dark colour. The
            // lowest channel has a say: at most 2 % of it may go under.
            double black = std::min(percentile(p.luma, 0.005, lit), percentile(p.low, 0.02, lit));
            black = std::clamp((black - 0.005) * kBlackShare, 0.0, kBlackMost);
            double white = std::clamp(percentile(p.high, 0.995, lit) + 0.005, 0.4, 1.0);
            if (black < 0.01)
                black = 0;
            if (white > 0.99)
                white = 1;
            // Taking the black point away darkens everything above it; the
            // midtone puts the median back where it was (as the white
            // point alone leaves it), and from there moves it as above.
            const double measured = percentile(p.luma, 0.5, lit);
            const double median = std::clamp((measured - black) / (white - black), 0.02, 0.98);
            double target = std::clamp(measured / white, 0.02, 0.98);
            if (target < kDarkMedian && !keep_dark) // (a night scene is dark on purpose)
                target += 0.6 * (kDarkMedian - target);
            else if (target > kBrightMedian)
                target -= 0.3 * (target - kBrightMedian);
            // Levels: out = in^(1/gamma).
            double gamma = std::clamp(std::log(median) / std::log(target), 0.85, 1.5);
            if (std::abs(gamma - 1.0) < 0.03)
                gamma = 1;
            take(chain, frame, "levels",
                 {{"in_black", round3(black)}, {"in_white", round3(white)}, {"gamma", round2(gamma)}});
            return std::max(1.0, gamma) / (white - black);
        }

        // A picture still flat after Levels (its tones bunched together).
        // Contrast turns about mid-grey and clips what it pushes past either
        // end, so it gets no more than the room the channels leave it.
        void contrast(nlohmann::json &chain, Frame &frame)
        {
            const Planes p = planesOf(frame.pixels);
            const cv::Mat lit = litOf(p);
            cv::Scalar mean, deviation;
            cv::meanStdDev(p.luma, mean, deviation, lit);
            const double spread = std::max(deviation[0], 0.02);
            if (spread >= kFlatSpread)
                return;
            const double low = percentile(p.low, 0.02, lit), high = percentile(p.high, 0.98, lit);
            const double room = std::min(0.5 / std::max(0.5 - low, 1e-3), 0.5 / std::max(high - 0.5, 1e-3)) - 1.0;
            const double amount = round2(std::clamp(std::min((kOrdinarySpread / spread - 1.0) * 0.6, room), 0.0, 0.2));
            if (amount >= 0.03)
                take(chain, frame, "bright_contrast", {{"contrast", amount}});
        }

        // Colour that is weak is lifted part of the way to an ordinary
        // level, colour that is heavy is eased. A picture with next to no
        // colour is taken for black and white and left alone. "Ordinary"
        // is what the owner's photographs measure: half of them lie
        // between 0.12 and 0.20, and the first version, which called
        // everything under 0.28 weak, put colour into nine in ten.
        void saturation(nlohmann::json &chain, Frame &frame)
        {
            const Planes p = planesOf(frame.pixels);
            cv::Mat sat;
            cv::divide(p.high - p.low, cv::max(p.high, 1e-3f), sat);
            cv::Mat mask = (p.luma > 0.1f) & (p.luma < 0.9f);
            if (cv::countNonZero(mask) < 0.02 * static_cast<double>(frame.pixels.total()))
                return;
            const double s = cv::mean(sat, mask)[0];
            if (s < 0.04)
                return;
            double amount = 0;
            if (s < kWeakColour)
                amount = std::clamp((kOrdinaryColour / s - 1.0) * 0.5, 0.0, 0.15);
            else if (s > kHeavyColour)
                amount = -std::clamp((s - kHeavyColour) * 0.5, 0.0, 0.15);
            amount = round2(amount);
            if (std::abs(amount) >= 0.05)
                take(chain, frame, "saturation", {{"amount", amount}});
        }

        // Denoise for a noise reading. Colour noise is what shows, and
        // smoothing it costs no texture, so it gets most of the work.
        // Brightness is smoothed lightly and only where the picture is
        // flat: textured places keep their grain ("detail"). The version
        // before smoothed brightness everywhere and took fur, leaves and
        // cloth with the noise (owner, 2026-12-28).
        std::vector<std::pair<std::string, double>> denoiseFor(double seen)
        {
            return {{"luminance", round2(std::clamp((seen - 0.35) * 0.3, 0.03, 0.18))},
                    {"color", round2(std::min(0.5, (seen - 0.3) * 0.6 + 0.1))},
                    {"detail", 0.85}};
        }

        // ---- AUTO-2 ----------------------------------------------------

        // Thresholds of the readings and the palette (docs: TODO.md, AUTO-2).
        constexpr double kRegionLeast = 0.03;   // a region under this share of the frame gives no readings
        constexpr double kClipHigh = 0.985;     // a pixel whose brightest channel is at or over this is clipped
        constexpr double kClipLow = 0.015;      // one whose luma is at or under this is blocked
        constexpr double kHazeStart = 0.35;     // haze reading at which Dehaze starts
        constexpr double kHazeBlacks = 0.07;    // and only with the blacks lifted at least this far
        constexpr double kWideRange = 0.85;     // 1st to 99th percentile of light: a wide range
        constexpr double kDarkShare = 0.2;      // of the picture under kDarkTone: shadows to open
        constexpr double kDarkTone = 0.12;
        constexpr double kSkyBright = 0.78;     // a sky whose median is over this is toned down
        constexpr double kSkyGone = 0.25;       // of the sky clipped: nothing left to bring back
        constexpr double kSkyLeast = 0.15;      // a sky under this share of the frame gets no lane
        constexpr double kSubjectUnder = 0.15;  // subject darker than its surroundings by this
        constexpr double kTiltSure = 0.7;       // a horizon's tilt is believed from this confidence
        constexpr double kSkinDark = 0.35;      // skin whose median is under this is lifted

        struct RegionReading
        {
            bool known = false;
            double share = 0, median = 0, clipped = 0, blocked = 0;
        };

        cv::Mat fitted(const cv::Mat &coverage, const cv::Size &size)
        {
            if (coverage.empty())
                return cv::Mat();
            cv::Mat f;
            if (coverage.type() != CV_32FC1)
                coverage.convertTo(f, CV_32F, coverage.depth() == CV_8U ? 1.0 / 255.0 : 1.0);
            else
                f = coverage;
            if (f.size() != size)
                cv::resize(f, f, size, 0, 0, cv::INTER_AREA);
            return f;
        }

        RegionReading readRegion(const Planes &p, const cv::Mat &inside)
        {
            RegionReading r;
            if (inside.empty())
                return r;
            const double total = static_cast<double>(p.luma.total());
            const double n = cv::countNonZero(inside);
            r.share = n / total;
            if (r.share < kRegionLeast)
                return r;
            r.known = true;
            r.median = percentile(p.luma, 0.5, inside);
            r.clipped = cv::countNonZero((p.high >= static_cast<float>(kClipHigh)) & inside) / n;
            r.blocked = cv::countNonZero((p.luma <= static_cast<float>(kClipLow)) & inside) / n;
            return r;
        }

        // Haze, 0..1: how far the darkest of each neighbourhood sits above
        // black (He et al.'s dark channel, the median over the picture,
        // 0.45 and over reading as 1).
        // `outside`: where to look (a sky is bright in every channel
        // without any haze, so the reading is taken off it); empty = all.
        double hazeOf(const cv::Mat &bgr, const Planes &p, const cv::Mat &outside = cv::Mat())
        {
            const int k = std::max(3, (std::max(bgr.cols, bgr.rows) / 34) | 1);
            cv::Mat dark;
            cv::erode(p.low, dark, cv::getStructuringElement(cv::MORPH_RECT, cv::Size(k, k)));
            return std::clamp(percentile(dark, 0.5, outside) / 0.45, 0.0, 1.0);
        }

        // A masked step on the working copy: the picture the tool leaves
        // where the coverage is 1, the picture as it was where it is 0.
        void blendIn(Frame &frame, const Frame &changed, const cv::Mat &coverage)
        {
            std::vector<cv::Mat> a, b;
            cv::split(frame.pixels, a);
            cv::split(changed.pixels, b);
            for (int c = 0; c < 3; ++c)
                a[c] += coverage.mul(b[c] - a[c]);
            cv::merge(a, frame.pixels);
        }

        // Parse and apply one tool to a copy; false when the tool refuses it.
        bool tryTool(const Frame &frame, const std::string &tool_id, const std::vector<std::pair<std::string, double>> &values,
                     Frame &out, nlohmann::json &node)
        {
            const AdjustmentTool *tool = ToolRegistry::instance().find(tool_id);
            if (!tool)
                return false;
            nlohmann::json params = paramsFor(*tool, values);
            std::string error;
            auto state = tool->parse(params, error);
            if (!state || tool->isIdentity(*state))
                return false;
            out.pixels = frame.pixels.clone();
            out.base_to_canvas = frame.base_to_canvas;
            out.domain = frame.domain;
            RenderContext ctx;
            ctx.pixel_scale = out.pixelScale();
            tool->apply(*state, out, ctx);
            ChainEngine::ensure(out, Frame::Domain::Encoded);
            node = {{"tool", tool_id}, {"params", params}};
            return true;
        }

        std::string percent(double share)
        {
            char text[32];
            std::snprintf(text, sizeof(text), "%.0f%%", share * 100.0);
            return text;
        }
        std::string number(double v, int decimals = 2)
        {
            char text[32];
            std::snprintf(text, sizeof(text), "%.*f", decimals, v);
            return text;
        }
    }

    AutoEnhance::Already AutoEnhance::alreadySetBy(const nlohmann::json &chain)
    {
        Already set;
        if (!chain.is_array())
            return set;
        auto among = [](const std::string &id, std::initializer_list<const char *> ids) {
            return std::any_of(ids.begin(), ids.end(), [&](const char *x) { return id == x; });
        };
        for (const auto &node : chain)
        {
            if (!node.is_object())
                continue;
            if (node.contains("enabled") && node["enabled"].is_boolean() && !node["enabled"].get<bool>())
                continue;
            const std::string id = node.value("tool", std::string());
            set.colour = set.colour || among(id, {"white_balance", "color_filter", "channel_mixer", "color_grade", "monochrome", "hue"});
            set.tone = set.tone || among(id, {"exposure", "bright_contrast", "gamma", "levels", "curves", "dehaze"});
            set.saturation = set.saturation || among(id, {"saturation", "hsl", "monochrome"});
            set.noise = set.noise || among(id, {"denoise", "grain"});
            // (Grain as well: sharpening it makes it harsh.)
            set.sharpness = set.sharpness || among(id, {"sharpen", "clarity", "blur", "grain"});
        }
        return set;
    }

    nlohmann::json AutoEnhance::plan(const cv::Mat &picture_bgr8, double noise, const Already &already)
    {
        nlohmann::json chain = nlohmann::json::array();
        if (picture_bgr8.empty())
            return chain;
        // The measurements and the trial applications below read encoded
        // values (PIPE-COMPILE-1 §4: what reads the source does not change).
        Frame frame = ChainEngine::fromBgr8(picture_bgr8, Frame::Domain::Encoded);
        ChainEngine::fitFrame(frame, kMeasureSide);
        // (Shrinking averages light and hands the frame on linear.)
        ChainEngine::ensure(frame, Frame::Domain::Encoded);

        // A frame that is black (a lens cap, a failed scan) has nothing
        // to bring out: stretching it only makes a picture of its noise.
        bool one_hue = false;
        {
            const Planes p = planesOf(frame.pixels);
            const cv::Mat lit = litOf(p);
            if (cv::countNonZero(lit) < 0.02 * static_cast<double>(frame.pixels.total()) ||
                percentile(p.high, 0.995, lit) < kBlackFrame)
                return chain;
            one_hue = monochrome(frame.pixels, p);
        }

        if (!one_hue && !already.colour)
            whiteBalance(chain, frame);
        double stretch = 1.0;
        if (!already.tone)
        {
            stretch = levels(chain, frame);
            contrast(chain, frame);
        }
        if (!one_hue && !already.saturation)
            saturation(chain, frame);

        // Noise, as it will be once the tones are stretched: a picture
        // brightened a lot shows grain that was not worth removing before.
        // Denoise goes to the front of the chain, ahead of the steps that
        // amplify it; it moves none of the measurements above.
        const double seen = noise < 0 ? noise : std::min(1.0, noise * std::max(1.0, stretch / 1.5));
        const bool noisy = seen >= 0.45;
        if (noisy && !already.noise)
        {
            // Seen at full size on the owner's RAW files: 0.3 at ISO 6400
            // left skin like wax. Luminance stays light (some grain is
            // better than none of the texture); colour noise, which costs
            // little detail to remove, gets more.
            nlohmann::json front = nlohmann::json::array();
            take(front, frame, "denoise", denoiseFor(seen), false);
            for (const auto &n : chain)
                front.push_back(n);
            chain = std::move(front);
        }
        // A light sharpen last; lighter on a noisy picture, none on a very
        // noisy one (it would bring the grain back).
        if (seen < 0.8 && !already.sharpness)
        {
            if (noisy)
                take(chain, frame, "sharpen", {{"amount", 0.2}, {"threshold", 0.01}}, false);
            else
                take(chain, frame, "sharpen", {{"amount", 0.35}}, false);
        }
        return chain;
    }

    nlohmann::json AutoEnhance::planFor(const cv::Mat &picture_bgr8, double noise, const Regions &regions, const Kinds &kinds,
                                        Insight *insight)
    {
        return planned(picture_bgr8, noise, regions, kinds, insight, true);
    }

    void AutoEnhance::diagnose(const cv::Mat &picture_bgr8, double noise, const Regions &regions, const Kinds &kinds, Insight &insight)
    {
        planned(picture_bgr8, noise, regions, kinds, &insight, false);
    }

    nlohmann::json AutoEnhance::planned(const cv::Mat &picture_bgr8, double noise, const Regions &regions, const Kinds &kinds,
                                        Insight *insight, bool plan)
    {
        nlohmann::json chain = nlohmann::json::array();
        if (picture_bgr8.empty())
            return chain;
        Frame frame = ChainEngine::fromBgr8(picture_bgr8, Frame::Domain::Encoded);
        ChainEngine::fitFrame(frame, kMeasureSide);
        ChainEngine::ensure(frame, Frame::Domain::Encoded);
        const cv::Size size = frame.pixels.size();
        const bool sunset = kinds.count("sunset") > 0, fog = kinds.count("fog") > 0, night = kinds.count("night") > 0,
                   snow = kinds.count("snow") > 0, indoor = kinds.count("indoor") > 0;

        // ---- 1. diagnose ------------------------------------------------
        Planes p = planesOf(frame.pixels);
        bool one_hue = false;
        {
            const cv::Mat lit = litOf(p);
            if (cv::countNonZero(lit) < 0.02 * static_cast<double>(frame.pixels.total()) ||
                percentile(p.high, 0.995, lit) < kBlackFrame)
                return chain;
            one_hue = monochrome(frame.pixels, p);
        }
        cv::Mat sky_cover = fitted(regions.sky, size);
        const cv::Mat people_cover = fitted(regions.people, size), subject_cover = fitted(regions.subject, size);
        // A sky is over the picture: what the detector found lower down
        // (a white wall, a margin, water) is not treated as one.
        if (!sky_cover.empty())
        {
            cv::Mat rows;
            cv::reduce(sky_cover, rows, 1, cv::REDUCE_SUM, CV_64F);
            double all = 0, weighted = 0;
            for (int y = 0; y < rows.rows; ++y)
            {
                all += rows.at<double>(y);
                weighted += rows.at<double>(y) * y;
            }
            if (all <= 0 || weighted / all > 0.5 * size.height)
                sky_cover = cv::Mat();
        }
        const cv::Mat everywhere(size, CV_8U, cv::Scalar(255));
        const cv::Mat sky_in = sky_cover.empty() ? cv::Mat() : cv::Mat(sky_cover > 0.5f);
        const cv::Mat subject_in = subject_cover.empty() ? cv::Mat() : cv::Mat(subject_cover > 0.5f);
        // Skin: where the people are and the colour is a skin's (red over
        // green over blue, not grey, not dark).
        cv::Mat skin_in;
        if (!people_cover.empty() && !one_hue)
        {
            std::vector<cv::Mat> c;
            cv::split(frame.pixels, c);
            skin_in = (people_cover > 0.5f) & (c[2] > c[1]) & (c[1] > c[0]) & ((c[2] - c[0]) > 0.06f) & (c[2] > 0.15f);
        }
        const double total = static_cast<double>(frame.pixels.total());
        // (Haze is read off the ground; a picture that is nearly all sky gives none.)
        cv::Mat ground_in;
        if (!sky_in.empty())
        {
            ground_in = ~sky_in;
            cv::erode(ground_in, ground_in, cv::getStructuringElement(cv::MORPH_RECT, cv::Size(9, 9)));
        }
        const bool grounded = !ground_in.empty() && cv::countNonZero(ground_in) >= 0.2 * static_cast<double>(frame.pixels.total());
        const double haze = grounded ? hazeOf(frame.pixels, p, ground_in) : 0.0;
        const double clipped = cv::countNonZero(p.high >= static_cast<float>(kClipHigh)) / total;
        const double blocked = cv::countNonZero(p.luma <= static_cast<float>(kClipLow)) / total;
        const double range = percentile(p.luma, 0.99) - percentile(p.luma, 0.01);
        const double blacks = percentile(p.luma, 0.02);
        const double median = percentile(p.luma, 0.5);
        const double dark_share = cv::countNonZero(p.luma < static_cast<float>(kDarkTone)) / total;
        const RegionReading sky = readRegion(p, sky_in), subject = readRegion(p, subject_in), skin = readRegion(p, skin_in);
        double rest_at_first = median;
        if (sky.known)
        {
            const cv::Mat rest_in = ~sky_in;
            if (cv::countNonZero(rest_in) > 0)
                rest_at_first = percentile(p.luma, 0.5, rest_in);
        }
        if (insight)
        {
            auto saw = [&](const std::string &id, double value, const std::string &line) {
                insight->readings.emplace_back(id, value);
                insight->saw.push_back(line);
            };
            saw("brightness", median, "Brightness " + number(median));
            saw("range", range, "Range " + number(range));
            if (grounded)
                saw("haze", haze, "Haze " + number(haze));
            if (sky.known)
                insight->readings.emplace_back("ground.brightness", rest_at_first);
            saw("clipped_highlights", clipped, "Highlights clipped " + percent(clipped));
            saw("clipped_shadows", blocked, "Shadows blocked " + percent(blocked));
            if (noise >= 0)
                saw("noise", noise, "Noise " + number(noise));
            if (sky.known)
            {
                saw("sky.share", sky.share, "Sky " + percent(sky.share) + " of the frame, brightness " + number(sky.median) +
                                                ", " + percent(sky.clipped) + " clipped");
                insight->readings.emplace_back("sky.brightness", sky.median);
                insight->readings.emplace_back("sky.clipped", sky.clipped);
            }
            if (subject.known)
            {
                saw("subject.share", subject.share,
                    "Subject " + percent(subject.share) + " of the frame, brightness " + number(subject.median));
                insight->readings.emplace_back("subject.brightness", subject.median);
            }
            if (skin.known)
            {
                saw("skin.share", skin.share, "Skin " + percent(skin.share) + " of the frame, brightness " + number(skin.median));
                insight->readings.emplace_back("skin.brightness", skin.median);
            }
            for (const auto &k : kinds)
                insight->saw.push_back("Scene: " + k);
            double sure = 0;
            const double tilt = tiltOf(picture_bgr8, regions.sky, &sure);
            insight->tilt = tilt;
            insight->tilt_confidence = sure;
            if (sure > 0)
                saw("tilt", tilt, "Horizon tilted " + number(std::abs(tilt), 1) + "\u00b0");
            if (sure >= kTiltSure && std::abs(tilt) >= 0.5 && std::abs(tilt) <= 4.0)
            {
                insight->straighten = std::round(tilt * 10.0) / 10.0;
                insight->straighten_note = "Horizon tilted " + number(std::abs(tilt), 1) + "\u00b0";
            }
        }
        if (!plan)
            return chain;
        auto noted = [&](size_t from, const std::string &note) {
            for (size_t i = from; i < chain.size(); ++i)
                if (!chain[i].contains("note"))
                    chain[i]["note"] = note;
        };

        // ---- 2. the whole picture ----------------------------------------
        size_t at = chain.size();
        // A sunset keeps its warmth, a room under lamps half of it, and a night
        // scene the colour of its lights.
        if (!one_hue && !sunset && !night)
            whiteBalance(chain, frame, indoor ? 0.5 : 0.0);
        noted(at, "A colour cast on the greys");

        // Dehaze, in proportion, before the tones are set (Levels' black
        // point takes the rest). Outdoors only: a white wall has a high
        // dark channel too. Fog, snow and night keep theirs.
        // (A reading at the ceiling is a pale surface, a wall or a page, not air.)
        if (grounded && haze >= kHazeStart && haze < 0.95 && blacks >= kHazeBlacks && sky.known && sky.share >= 0.1 && !fog && !snow &&
            !night)
        {
            double amount = std::round(std::clamp((haze - 0.25) * 0.8, 0.08, 0.35) * 100.0) / 100.0;
            for (int attempt = 0; attempt < 2; ++attempt, amount = std::round(amount * 50.0) / 100.0)
            {
                Frame tried;
                nlohmann::json node;
                if (!tryTool(frame, "dehaze", {{"amount", amount}}, tried, node))
                    break;
                const Planes after = planesOf(tried.pixels);
                const double haze_after = hazeOf(tried.pixels, after, ground_in);
                const double blocked_after = cv::countNonZero(after.luma <= static_cast<float>(kClipLow)) / total;
                if (haze_after <= haze * 0.9 && blocked_after <= blocked + 0.01)
                {
                    node["note"] = "Haze " + number(haze);
                    chain.push_back(node);
                    frame.pixels = tried.pixels;
                    break;
                }
            }
        }

        at = chain.size();
        const double stretch = levels(chain, frame, night);
        noted(at, "The tones did not reach from black to white");
        at = chain.size();
        contrast(chain, frame);
        noted(at, "Flat: the tones are bunched together");

        // Shadows to open: a wide range with a good part of the picture
        // down in the dark, and that part not the point of the picture
        // (night). Highlights are the sky lane's when there is a sky.
        p = planesOf(frame.pixels);
        if (!night)
        {
            const double dark_now = cv::countNonZero(p.luma < static_cast<float>(kDarkTone)) / total;
            const double range_now = percentile(p.luma, 0.99) - percentile(p.luma, 0.01);
            if (range_now >= kWideRange && dark_now >= kDarkShare)
            {
                double shadows = std::round(std::clamp(0.15 + (dark_now - kDarkShare), 0.15, 0.45) * 100.0) / 100.0;
                for (int attempt = 0; attempt < 2; ++attempt, shadows = std::round(shadows * 50.0) / 100.0)
                {
                    Frame tried;
                    nlohmann::json node;
                    if (!tryTool(frame, "local_tone", {{"shadows", shadows}}, tried, node))
                        break;
                    const Planes after = planesOf(tried.pixels);
                    const double dark_after = cv::countNonZero(after.luma < static_cast<float>(kDarkTone)) / total;
                    const double clipped_after = cv::countNonZero(after.high >= static_cast<float>(kClipHigh)) / total;
                    const double clipped_now = cv::countNonZero(p.high >= static_cast<float>(kClipHigh)) / total;
                    if (dark_after <= dark_now * 0.9 && clipped_after <= clipped_now + 0.005)
                    {
                        node["note"] = percent(dark_share) + " of the picture in deep shadow";
                        chain.push_back(node);
                        frame.pixels = tried.pixels;
                        break;
                    }
                }
            }
        }

        // ---- 3. the regions, each a masked lane of one split --------------
        nlohmann::json lanes = nlohmann::json::array();
        auto lane = [&](const char *name, const char *source, const cv::Mat &coverage, const std::string &note,
                        const std::vector<std::pair<std::string, std::vector<std::pair<std::string, double>>>> &steps,
                        const std::function<bool(const Planes &before, const Planes &after)> &better) {
            std::vector<std::pair<std::string, std::vector<std::pair<std::string, double>>>> trying = steps;
            for (int attempt = 0; attempt < 2; ++attempt)
            {
                Frame work;
                work.pixels = frame.pixels.clone();
                work.domain = frame.domain;
                work.base_to_canvas = frame.base_to_canvas;
                nlohmann::json nodes = nlohmann::json::array();
                for (const auto &step : trying)
                {
                    Frame out;
                    nlohmann::json node;
                    if (tryTool(work, step.first, step.second, out, node))
                    {
                        work.pixels = out.pixels;
                        nodes.push_back(node);
                    }
                }
                if (nodes.empty())
                    return;
                Frame merged;
                merged.pixels = frame.pixels.clone();
                merged.domain = frame.domain;
                blendIn(merged, work, coverage);
                if (better(planesOf(frame.pixels), planesOf(merged.pixels)))
                {
                    lanes.push_back({{"name", name},
                                     {"note", note},
                                     {"mask", {{"components", nlohmann::json::array({{{"source", source}}})}}},
                                     {"merge", {{"blend", "normal"}, {"strength", 1.0}}},
                                     {"steps", nodes}});
                    frame.pixels = merged.pixels;
                    return;
                }
                for (auto &step : trying)
                    for (auto &v : step.second)
                        v.second = std::round(v.second * 50.0) / 100.0;
            }
        };
        // The sky: judged on the photograph as it came (the tone steps
        // above put its brightest part at white, and a sky is often that),
        // toned down on the picture as it stands now.
        p = planesOf(frame.pixels);
        const RegionReading sky_now = readRegion(p, sky_in);
        if (sky.known && sky_now.known && sky.share >= kSkyLeast && sky.median >= kSkyBright && sky.clipped < kSkyGone && !snow && !fog)
        {
            const bool far_brighter = sky.median >= rest_at_first + 0.3;
            if (sky.clipped >= 0.02 || far_brighter)
            {
                const double ev = -std::round(std::clamp(0.15 + (sky.median - kSkyBright) * 1.0, 0.15, 0.35) * 20.0) / 20.0;
                const double highlights = -std::round(std::clamp(0.2 + sky.clipped * 2.0, 0.2, 0.6) * 100.0) / 100.0;
                lane("Sky", "sky", sky_cover,
                     sky.clipped >= 0.02 ? "Sky " + percent(sky.clipped) + " clipped" : "Sky far brighter than the rest",
                     // (Its highlights are brought back; the whole sky is
                     // darkened only when it outshines the rest, which is
                     // where an edge of the mask would otherwise show.)
                     far_brighter ? std::vector<std::pair<std::string, std::vector<std::pair<std::string, double>>>>{
                                        {"local_tone", {{"highlights", highlights}}}, {"exposure", {{"ev", ev}}}}
                                  : std::vector<std::pair<std::string, std::vector<std::pair<std::string, double>>>>{
                                        {"local_tone", {{"highlights", highlights}}}},
                     [&](const Planes &, const Planes &after) {
                         const RegionReading r = readRegion(after, sky_in);
                         // (A sky stays the light part of the picture.)
                         return r.known && r.median < sky_now.median - 0.005 && r.median > 0.6;
                     });
            }
        }
        bool skin_lifted = false;
        const RegionReading skin_now = readRegion(planesOf(frame.pixels), skin_in);
        if (skin_now.known && skin_now.median < kSkinDark && !night)
        {
            const double ev = std::round(std::clamp((0.45 - skin_now.median) * 1.5, 0.15, 0.5) * 20.0) / 20.0;
            const size_t had = lanes.size();
            cv::Mat skin_cover = cv::Mat::zeros(size, CV_32FC1);
            people_cover.copyTo(skin_cover, skin_in);
            lane("Skin", "skin", skin_cover,
                 "Skin underexposed (brightness " + number(skin_now.median) + ")", {{"exposure", {{"ev", ev}}}},
                 [&](const Planes &before, const Planes &after) {
                     const RegionReading r = readRegion(after, skin_in);
                     const double clipped_before = cv::countNonZero(before.high >= static_cast<float>(kClipHigh)) / total;
                     const double clipped_after = cv::countNonZero(after.high >= static_cast<float>(kClipHigh)) / total;
                     return r.known && r.median > skin_now.median + 0.02 && clipped_after <= clipped_before + 0.005;
                 });
            skin_lifted = lanes.size() > had;
        }
        const Planes p_now = planesOf(frame.pixels);
        const RegionReading subject_now = readRegion(p_now, subject_in);
        if (subject_now.known && subject_now.share <= 0.6 && !skin_lifted && !night)
        {
            const cv::Mat around = ~subject_in;
            const double surround = cv::countNonZero(around) > 0 ? percentile(p_now.luma, 0.5, around) : subject_now.median;
            if (subject_now.median < surround - kSubjectUnder && subject_now.median < 0.4)
            {
                const double ev = std::round(std::clamp((surround - subject_now.median) * 2.0, 0.2, 0.5) * 20.0) / 20.0;
                lane("Subject", "subject", subject_cover,
                     "Subject darker than its surroundings (" + number(subject_now.median) + " against " + number(surround) + ")",
                     {{"exposure", {{"ev", ev}}}},
                     [&](const Planes &before, const Planes &after) {
                         const RegionReading r = readRegion(after, subject_in);
                         const double clipped_before = cv::countNonZero(before.high >= static_cast<float>(kClipHigh)) / total;
                         const double clipped_after = cv::countNonZero(after.high >= static_cast<float>(kClipHigh)) / total;
                         return r.known && r.median > subject_now.median + 0.02 && clipped_after <= clipped_before + 0.005;
                     });
            }
        }
        if (!lanes.empty())
        {
            std::string note;
            for (const auto &l : lanes)
                note += (note.empty() ? "" : "; ") + l.value("note", std::string());
            chain.push_back({{"tool", "split"}, {"lanes", lanes}, {"note", note}});
        }

        // ---- 4. colour, noise, sharpness: as AUTO-1 ------------------------
        at = chain.size();
        if (!one_hue)
            saturation(chain, frame);
        noted(at, "Colour weaker or heavier than ordinary");
        const double seen = noise < 0 ? noise : std::min(1.0, noise * std::max(1.0, stretch / 1.5));
        // (The grain of a black-and-white picture is part of it.)
        const bool noisy = seen >= 0.45 && !one_hue;
        if (noisy)
        {
            nlohmann::json front = nlohmann::json::array();
            take(front, frame, "denoise", denoiseFor(seen), false);
            for (auto &n : front)
                n["note"] = "Noise " + number(noise);
            for (const auto &n : chain)
                front.push_back(n);
            chain = std::move(front);
        }
        if (seen < 0.8)
        {
            at = chain.size();
            if (noisy)
                take(chain, frame, "sharpen", {{"amount", 0.2}, {"threshold", 0.01}}, false);
            else
                take(chain, frame, "sharpen", {{"amount", 0.35}}, false);
            noted(at, "A light sharpen for the screen");
        }
        return chain;
    }

    void AutoEnhance::addParameter(nlohmann::json &nodes)
    {
        const nlohmann::json declaration = {
            {"label", "Auto"},
            {"min", 0.0},
            {"max", 1.5},
            {"default", 1.0},
            {"description", "How much of Auto's correction is applied: 0 is the photograph as it was, 1 what Auto worked out, "
                            "up to 1.5 half as much again."}};
        std::function<void(nlohmann::json &)> drive = [&](nlohmann::json &node) {
            if (!node.is_object())
                return;
            if (node.contains("lanes") && node["lanes"].is_array())
            {
                for (auto &lane : node["lanes"])
                {
                    if (lane.contains("steps") && lane["steps"].is_array())
                        for (auto &step : lane["steps"])
                            drive(step);
                    // The lane itself fades in with the slider: nothing of
                    // it at 0, all of it from 1 on.
                    lane["drivers"] = {{"strength",
                                        {{"param", kParameter},
                                         {"points", nlohmann::json::array({{0.0, 0.0}, {1.0, 1.0}, {1.5, 1.0}})},
                                         {"declaration", declaration},
                                         {"value", 1.0}}}};
                }
                return;
            }
            const AdjustmentTool *tool = ToolRegistry::instance().find(node.value("tool", std::string()));
            if (!tool || tool->descriptor().category == ToolCategory::Geometry || !node.contains("params"))
                return;
            nlohmann::json drivers = nlohmann::json::object();
            for (const auto &spec : tool->descriptor().params)
            {
                if (spec.kind != ParamSpec::Kind::Number || !node["params"].contains(spec.id) || !node["params"][spec.id].is_number())
                    continue;
                const double value = node["params"][spec.id].get<double>();
                if (std::abs(value - spec.def) < 1e-9)
                    continue;
                const double further = std::clamp(spec.def + 1.5 * (value - spec.def), spec.min, spec.max);
                drivers[spec.id] = {{"param", kParameter},
                                    {"points", nlohmann::json::array({{0.0, spec.def}, {1.0, value}, {1.5, round3(further)}})},
                                    {"declaration", declaration},
                                    {"value", 1.0}};
            }
            if (!drivers.empty())
                node["drivers"] = drivers;
        };
        for (auto &node : nodes)
            drive(node);
    }

    double AutoEnhance::tiltOf(const cv::Mat &picture_bgr8, const cv::Mat &sky, double *confidence)
    {
        if (confidence)
            *confidence = 0;
        if (picture_bgr8.empty() || sky.empty())
            return 0;
        cv::Mat grey;
        cv::cvtColor(picture_bgr8, grey, cv::COLOR_BGR2GRAY);
        const double f = static_cast<double>(kMeasureSide) / std::max(grey.cols, grey.rows);
        if (f < 1.0)
            cv::resize(grey, grey, cv::Size(), f, f, cv::INTER_AREA);
        const cv::Mat cover = fitted(sky, grey.size());
        if (cv::countNonZero(cover > 0.5f) < 0.08 * static_cast<double>(grey.total()))
            return 0;
        cv::GaussianBlur(grey, grey, cv::Size(0, 0), 1.0);
        // Where the sky ends, column by column: the foot of the run of sky
        // that starts highest, moved to the strongest edge within a few
        // pixels of it (the mask is coarser than the picture).
        std::vector<cv::Point2d> foot;
        const int reach = 4;
        for (int x = 0; x < cover.cols; ++x)
        {
            int y = 0;
            while (y < cover.rows && cover.at<float>(y, x) <= 0.5f)
                ++y;
            if (y > cover.rows / 4) // the sky does not start near the top here
                continue;
            while (y < cover.rows && cover.at<float>(y, x) > 0.5f)
                ++y;
            if (y >= cover.rows - reach - 1 || y <= reach + 1)
                continue;
            int best = -1, step = 0;
            for (int t = y - reach; t <= y + reach; ++t)
            {
                const int d = std::abs(static_cast<int>(grey.at<uchar>(t + 1, x)) - static_cast<int>(grey.at<uchar>(t - 1, x)));
                if (d > step)
                {
                    step = d;
                    best = t;
                }
            }
            if (best >= 0 && step >= 8)
                foot.emplace_back(x, best);
        }
        if (foot.size() < 0.5 * cover.cols)
            return 0;
        // The straight line most of those points lie on (a horizon is
        // straight; a ridge, a treeline or a roofscape is not, and few of
        // its points agree with any one line).
        const double tolerance = 1.5;
        size_t most = 0;
        double best_a = 0, best_b = 0;
        const size_t n = foot.size();
        for (size_t trial = 0; trial < 240; ++trial)
        {
            const size_t i = (trial * 7919) % n, j = (i + n / 3 + (trial * 104729) % (n / 3 + 1)) % n;
            if (std::abs(foot[i].x - foot[j].x) < cover.cols * 0.2)
                continue;
            const double a = (foot[j].y - foot[i].y) / (foot[j].x - foot[i].x), b = foot[i].y - a * foot[i].x;
            if (std::abs(a) > std::tan(8.0 * CV_PI / 180.0))
                continue;
            size_t count = 0;
            for (const auto &pt : foot)
                count += std::abs(pt.y - (a * pt.x + b)) <= tolerance ? 1 : 0;
            if (count > most)
            {
                most = count;
                best_a = a;
                best_b = b;
            }
        }
        if (most < 2)
            return 0;
        // Least squares over the points that agree.
        double sx = 0, sy = 0, sxx = 0, sxy = 0, m = 0;
        for (const auto &pt : foot)
            if (std::abs(pt.y - (best_a * pt.x + best_b)) <= tolerance)
            {
                sx += pt.x;
                sy += pt.y;
                sxx += pt.x * pt.x;
                sxy += pt.x * pt.y;
                m += 1;
            }
        const double denominator = m * sxx - sx * sx;
        if (std::abs(denominator) < 1e-9)
            return 0;
        const double a = (m * sxy - sx * sy) / denominator, b = (sy - a * sx) / m;
        // Sure when nearly all the points agree and they span most of the width.
        double sure = std::clamp((m / static_cast<double>(n)) * std::min(1.0, m / (0.6 * cover.cols)), 0.0, 1.0);
        const double angle = levelingAngle(0, b, cover.cols, a * cover.cols + b);
        // The foot of the sky is not always the horizon (a far shore, a
        // bank of cloud, a ridge): a long straight edge elsewhere in the
        // picture that runs at another angle (the waterline under that
        // shore) means it is not known which of them is level.
        cv::Mat edges;
        cv::Canny(grey, edges, 30, 90);
        std::vector<cv::Vec4i> lines;
        cv::HoughLinesP(edges, lines, 1, CV_PI / 720.0, 60, 0.35 * grey.cols, 8);
        for (const auto &l : lines)
        {
            const double dx = l[2] - l[0], dy = l[3] - l[1];
            if (std::abs(dx) < 1 || std::abs(std::atan2(dy, dx) * 180.0 / CV_PI) > 10.0)
                continue;
            if (std::abs(levelingAngle(l[0], l[1], l[2], l[3]) - angle) > 1.5)
            {
                sure = 0;
                break;
            }
        }
        if (confidence)
            *confidence = sure;
        return angle;
    }

    void AutoEnhance::configureKinds(KindsFor kinds)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_kinds = std::move(kinds);
    }

    void AutoEnhance::configure(BaseLoader loader, Prepare prepare)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_loader = std::move(loader);
        g_prepare = std::move(prepare);
    }

    namespace
    {
        // What Auto is told about a file beside its pixels.
        struct Gathered
        {
            AutoEnhance::Regions regions;
            AutoEnhance::Kinds kinds;
            double noise = -1;
        };
        Gathered gather(const std::string &file_path)
        {
            using Regions = AutoEnhance::Regions;
            using Kinds = AutoEnhance::Kinds;
            using KindsFor = AutoEnhance::KindsFor;
            // The regions, from the detectors (each answers once per file and
            // is the mask the lanes then render with).
            Regions regions;
            auto &masks = MaskService::instance();
            const nlohmann::json refine = {{"refine", true}};
            if (masks.coverage(file_path, "sky", refine, true, regions.sky) != MaskService::Status::Ready)
                regions.sky = cv::Mat();
            if (masks.coverage(file_path, "people", refine, true, regions.people) != MaskService::Status::Ready)
                regions.people = cv::Mat();
            // (The people detector also answers for an animal; skin is only
            // looked for where a face was found too.)
            if (!regions.people.empty())
            {
                cv::Mat faces;
                if (masks.coverage(file_path, "faces", nlohmann::json::object(), true, faces) != MaskService::Status::Ready || faces.empty() ||
                    cv::countNonZero(faces > 0.5f) == 0)
                    regions.people = cv::Mat();
            }
            if (masks.coverage(file_path, "subject", refine, true, regions.subject) != MaskService::Status::Ready)
                regions.subject = cv::Mat();
            Kinds kinds;
            {
                KindsFor kinds_for;
                {
                    std::lock_guard<std::mutex> lock(g_mutex);
                    kinds_for = g_kinds;
                }
                if (kinds_for)
                    kinds = kinds_for(file_path);
            }
            const SceneSignals signals = SignalService::instance().forFile(file_path);
            const double noise = signals.value(SceneSignals::kNoise, -1.0);
            Gathered out;
            out.regions = regions;
            out.kinds = kinds;
            out.noise = noise;
            return out;
        }
    }

    std::optional<std::map<std::string, double>> AutoEnhance::readingsFor(const std::string &file_path)
    {
        BaseLoader loader;
        Prepare prepare;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            loader = g_loader;
            prepare = g_prepare;
        }
        if (prepare)
            prepare(file_path);
        Size base_full{0, 0};
        const cv::Mat base = loader ? loader(file_path, kMeasureSide, base_full) : cv::Mat();
        if (base.empty())
            return std::nullopt;
        const Gathered seen = gather(file_path);
        Insight insight;
        diagnose(base, seen.noise, seen.regions, seen.kinds, insight);
        static const std::map<std::string, const char *> paths = {
            {"haze", PictureFacts::kHaze},
            {"range", PictureFacts::kRange},
            {"sky.brightness", PictureFacts::kSkyBrightness},
            {"sky.clipped", PictureFacts::kSkyHighlights},
            {"ground.brightness", PictureFacts::kGroundBrightness},
            {"subject.brightness", PictureFacts::kSubjectBrightness},
            {"skin.share", PictureFacts::kSkin},
            {"skin.brightness", PictureFacts::kSkinBrightness}};
        std::map<std::string, double> out;
        for (const auto &[id, value] : insight.readings)
        {
            const auto path = paths.find(id);
            if (path != paths.end())
                out[path->second] = value;
        }
        if (insight.tilt_confidence >= kTiltSure)
            out[PictureFacts::kTilt] = insight.tilt;
        return out;
    }

    bool AutoEnhance::isAutoNode(const nlohmann::json &node)
    {
        if (!node.is_object() || !node.contains("group") || !node["group"].is_object())
            return false;
        const std::string id = node["group"].value("id", std::string());
        return id.rfind(kGroupIdPrefix, 0) == 0;
    }

    bool AutoEnhance::isAutoGeometry(const nlohmann::json &node)
    {
        if (!node.is_object() || !node.contains(kGeometryMark) || !node[kGeometryMark].is_object() || !node.contains("params") ||
            !node["params"].is_object())
            return false;
        const nlohmann::json &written = node[kGeometryMark].value("params", nlohmann::json::object());
        if (!written.is_object() || written.empty())
            return false;
        for (auto it = written.begin(); it != written.end(); ++it)
        {
            if (!node["params"].contains(it.key()))
                return false;
            const nlohmann::json &now = node["params"][it.key()];
            if (it->is_number() && now.is_number())
            {
                if (std::abs(it->get<double>() - now.get<double>()) > 1e-6)
                    return false;
            }
            else if (*it != now)
                return false;
        }
        return true;
    }

    AdjustmentStore::CommitResult AutoEnhance::apply(const std::string &file_path)
    {
        AdjustmentStore::CommitResult result;
        BaseLoader loader;
        Prepare prepare;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            loader = g_loader;
            prepare = g_prepare;
        }
        if (prepare)
            prepare(file_path);
        Size base_full{0, 0};
        cv::Mat base = loader ? loader(file_path, kMeasureSide, base_full) : cv::Mat();
        if (base.empty())
        {
            result.outcome = AdjustmentStore::Outcome::NotFound;
            result.error = "The photo could not be read.";
            return result;
        }

        // The chain without what Auto added before.
        nlohmann::json current = nlohmann::json::array();
        std::string error;
        const std::string current_text = AdjustmentStore::instance().documentJsonFor(file_path);
        if (!current_text.empty())
            RecipeStore::parseChain(current_text, current, error);
        // (And without the lens and straighten steps Auto put in front,
        // as long as they are still as Auto wrote them: one the user has
        // changed since is the user's, and stays.)
        nlohmann::json rest = nlohmann::json::array();
        for (const auto &node : current)
            if (!isAutoNode(node) && !isAutoGeometry(node))
                rest.push_back(node);

        // AUTO-2 (owner, 2026-12-28): Auto corrects the photograph itself.
        // It measures the source, not the look on it, and its group goes
        // at the front of the chain, behind the geometry that is there and
        // under everything else.
        auto isGeometry = [](const nlohmann::json &node) {
            const AdjustmentTool *tool = ToolRegistry::instance().find(node.value("tool", std::string()));
            return tool && tool->descriptor().category == ToolCategory::Geometry;
        };
        size_t at = 0;
        while (at < rest.size() && isGeometry(rest[at]))
            ++at;
        bool has_geometry = false, has_lens = false;
        for (const auto &node : rest)
        {
            has_geometry = has_geometry || isGeometry(node);
            has_lens = has_lens || node.value("tool", std::string()) == LensTool::kId;
        }

        const Gathered seen = gather(file_path);
        const Regions &regions = seen.regions;
        const Kinds &kinds = seen.kinds;
        const double noise = seen.noise;
        Insight insight;
        nlohmann::json nodes = planFor(base, noise, regions, kinds, &insight);

        // Geometry joins the chain's own, in front, outside the group, so
        // that taking the Auto group away does not move the frame: lens
        // corrections when the lens is known, and a straighten (with the
        // crop a straighten needs) when the chain has no geometry yet.
        nlohmann::json geometry = nlohmann::json::array();
        if (!has_lens)
        {
            LensQuery query;
            if (AdjustmentStore::instance().lensQueryFor(file_path, query))
            {
                const LensMatch match = LensProfiles::instance().match(query);
                const auto *tool = dynamic_cast<const LensTool *>(ToolRegistry::instance().find(LensTool::kId));
                if (match.found && tool)
                {
                    nlohmann::json params = match.params;
                    params["profile"] = match.lens;
                    params = tool->withinLimits(params);
                    std::string refused;
                    auto state = tool->parse(params, refused);
                    if (state && !tool->isIdentity(*state))
                        geometry.push_back({{"tool", LensTool::kId}, {"params", params}, {"note", "Lens: " + match.lens}});
                }
            }
        }
        if (!has_geometry && insight.straighten != 0 && base_full.width > 0 && base_full.height > 0)
        {
            const AdjustmentTool *rotate = ToolRegistry::instance().find("rotate");
            const AdjustmentTool *crop = ToolRegistry::instance().find("crop");
            if (rotate && crop)
            {
                const NormRect fit = largestInscribedRect(base_full, 0, insight.straighten);
                geometry.push_back({{"tool", "rotate"},
                                    {"params", paramsFor(*rotate, {{"angle", insight.straighten}})},
                                    {"note", insight.straighten_note}});
                geometry.push_back({{"tool", "crop"},
                                    {"params", paramsFor(*crop, {{"left", fit.left}, {"top", fit.top}, {"width", fit.width}, {"height", fit.height}})},
                                    {"note", "The frame a straightened picture keeps"}});
            }
        }
        if (nodes.empty() && geometry.empty())
        {
            result.outcome = AdjustmentStore::Outcome::Invalid;
            result.error = "Auto found nothing to correct in this photo.";
            return result;
        }
        addParameter(nodes);
        const std::string group_id = kGroupIdPrefix + AdjustmentDocument::newNodeId();
        bool first = true;
        for (auto &n : nodes)
        {
            n["id"] = AdjustmentDocument::newNodeId();
            n["group"] = {{"id", group_id}, {"name", kGroupName}};
            if (first)
                n["saw"] = insight.saw; // "What Auto saw", kept with the group's first step
            first = false;
        }
        for (auto &n : geometry)
        {
            n["id"] = AdjustmentDocument::newNodeId();
            n[kGeometryMark] = {{"params", n["params"]}};
        }

        auto assemble = [&](const nlohmann::json &front) {
            nlohmann::json merged = nlohmann::json::array();
            for (const auto &n : front)
                merged.push_back(n);
            for (size_t i = 0; i < at; ++i)
                merged.push_back(rest[i]);
            for (const auto &n : nodes)
                merged.push_back(n);
            for (size_t i = at; i < rest.size(); ++i)
                merged.push_back(rest[i]);
            return merged;
        };
        auto sound = [&](const nlohmann::json &chain) {
            nlohmann::json doc_json = {{"format", AdjustmentDocument::kFormat}, {"version", AdjustmentDocument::kVersion}, {"chain", chain}};
            AdjustmentDocument parsed;
            RenderPlan compiled;
            std::string why;
            return Drivers::validate(chain, ToolRegistry::instance(), why) && AdjustmentDocument::parse(doc_json.dump(), parsed, why) &&
                   parsed.compile(ToolRegistry::instance(), compiled, why);
        };
        // A chain the geometry would break (a crop of the user's that no
        // longer fits) is committed without Auto's geometry.
        nlohmann::json merged = assemble(geometry);
        if (!geometry.empty() && !sound(merged))
            merged = assemble(nlohmann::json::array());
        if (nodes.empty() && merged.size() == rest.size())
        {
            result.outcome = AdjustmentStore::Outcome::Invalid;
            result.error = "Auto found nothing to correct in this photo.";
            return result;
        }
        nlohmann::json doc = {{"format", AdjustmentDocument::kFormat},
                              {"version", AdjustmentDocument::kVersion},
                              {"chain", merged}};
        return AdjustmentStore::instance().setDocument(file_path, doc.dump(), "Auto");
    }
}
