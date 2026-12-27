#include "adjustments/auto_enhance.hpp"
#include "adjustments/adjustment_document.hpp"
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
        void whiteBalance(nlohmann::json &chain, Frame &frame)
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
        double levels(nlohmann::json &chain, Frame &frame)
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
            if (target < kDarkMedian)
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
            const double luminance = round2(std::clamp((seen - 0.3) * 0.4, 0.05, 0.22));
            nlohmann::json front = nlohmann::json::array();
            take(front, frame, "denoise", {{"luminance", luminance}, {"color", round2(std::min(0.5, luminance * 1.5 + 0.1))}}, false);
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

    void AutoEnhance::configure(BaseLoader loader, Prepare prepare)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_loader = std::move(loader);
        g_prepare = std::move(prepare);
    }

    bool AutoEnhance::isAutoNode(const nlohmann::json &node)
    {
        if (!node.is_object() || !node.contains("group") || !node["group"].is_object())
            return false;
        const std::string id = node["group"].value("id", std::string());
        return id.rfind(kGroupIdPrefix, 0) == 0;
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

        // The chain without what Auto added before, and where that was.
        nlohmann::json current = nlohmann::json::array();
        std::string error;
        const std::string current_text = AdjustmentStore::instance().documentJsonFor(file_path);
        if (!current_text.empty())
            RecipeStore::parseChain(current_text, current, error);
        nlohmann::json rest = nlohmann::json::array();
        size_t at = current.size();
        bool had = false;
        for (size_t i = 0; i < current.size(); ++i)
        {
            if (isAutoNode(current[i]))
            {
                if (!had)
                    at = rest.size();
                had = true;
            }
            else
                rest.push_back(current[i]);
        }
        if (!had)
            at = rest.size();

        // The photo as it reaches Auto's place: the whole of the rest of
        // the chain for a new row (it goes at the end), the steps before
        // it for one that is replaced.
        nlohmann::json before = nlohmann::json::array();
        for (size_t i = 0; i < at; ++i)
            before.push_back(rest[i]);
        Frame frame = ChainEngine::fromBgr8(base);
        if (!before.empty())
        {
            nlohmann::json doc_json = {{"format", AdjustmentDocument::kFormat},
                                       {"version", AdjustmentDocument::kVersion},
                                       {"chain", before}};
            AdjustmentDocument doc;
            RenderPlan plan;
            if (AdjustmentDocument::parse(doc_json.dump(), doc, error) && doc.compile(ToolRegistry::instance(), plan, error))
            {
                RenderPlan::RenderOptions options;
                options.file_path = file_path;
                plan.render(frame, 0, nullptr, options);
            }
        }
        const Already already = alreadySetBy(before);
        const SceneSignals signals = SignalService::instance().forFile(file_path);
        const cv::Mat measured = ChainEngine::toBgr8(frame);
        const double noise = signals.value(SceneSignals::kNoise, -1.0);
        nlohmann::json nodes = plan(measured, noise, already);
        if (nodes.empty())
        {
            result.outcome = AdjustmentStore::Outcome::Invalid;
            // Held back, or nothing to say in any case (a black frame)?
            const bool held = !plan(measured, noise, Already()).empty();
            result.error = held ? "Auto found nothing to add: the steps before it already set what it would correct."
                                : "Auto found nothing to correct in this photo.";
            return result;
        }
        const std::string group_id = kGroupIdPrefix + AdjustmentDocument::newNodeId();
        for (auto &n : nodes)
        {
            n["id"] = AdjustmentDocument::newNodeId();
            n["group"] = {{"id", group_id}, {"name", kGroupName}};
        }

        nlohmann::json merged = nlohmann::json::array();
        for (size_t i = 0; i < at; ++i)
            merged.push_back(rest[i]);
        for (const auto &n : nodes)
            merged.push_back(n);
        for (size_t i = at; i < rest.size(); ++i)
            merged.push_back(rest[i]);
        nlohmann::json doc = {{"format", AdjustmentDocument::kFormat},
                              {"version", AdjustmentDocument::kVersion},
                              {"chain", merged}};
        return AdjustmentStore::instance().setDocument(file_path, doc.dump(), "Auto");
    }
}
