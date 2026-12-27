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

        // The value below which `fraction` of a [0,1] plane lies.
        double percentile(const cv::Mat &plane, double fraction)
        {
            const int bins = 1024;
            int channels[] = {0};
            int size[] = {bins};
            float range[] = {0.0f, 1.0f + 1e-6f};
            const float *ranges[] = {range};
            cv::Mat hist;
            cv::calcHist(&plane, 1, channels, cv::Mat(), hist, 1, size, ranges);
            const double want = fraction * static_cast<double>(plane.total());
            double seen = 0;
            for (int i = 0; i < bins; ++i)
            {
                seen += hist.at<float>(i);
                if (seen >= want)
                    return static_cast<double>(i) / (bins - 1);
            }
            return 1.0;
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
        bool castOf(const cv::Mat &bgr, const cv::Mat &mask, double &temperature, double &tint)
        {
            const AdjustmentTool *tool = ToolRegistry::instance().find("white_balance");
            if (!tool || cv::countNonZero(mask) < 0.01 * static_cast<double>(bgr.total()))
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

        // A colour cast. Where the picture has enough nearly grey,
        // mid-bright pixels, their average says what the light did to grey
        // and most of that is removed. Where it has none (a sunset, a
        // forest, tungsten light) there is only the average of everything,
        // which a coloured subject skews as much as the light does. Then
        // only the blue-amber axis is touched, only when the dark and the
        // bright halves of the picture lean the same way (light colours
        // every tone; a subject seldom does), and only by a little.
        void whiteBalance(nlohmann::json &chain, Frame &frame)
        {
            const Planes p = planesOf(frame.pixels);
            const cv::Mat usable = (p.luma > 0.15f) & (p.luma < 0.85f) & (p.high < 0.98f);
            cv::Mat sat;
            cv::divide(p.high - p.low, cv::max(p.high, 1e-3f), sat);
            const cv::Mat neutral = usable & (sat < 0.3f);
            const double total = static_cast<double>(frame.pixels.total());
            double temperature = 0, tint = 0;
            if (cv::countNonZero(neutral) >= 0.1 * total)
            {
                if (!castOf(frame.pixels, neutral, temperature, tint))
                    return;
                // PIPE-COMPILE-1 §8: the gains act on light now, where the
                // same cast is about 2.2 times the slider it was on encoded
                // values; the limits moved with it (0.3 before).
                temperature = std::clamp(temperature * 0.85, -0.66, 0.66);
                tint = std::clamp(tint * 0.85, -0.66, 0.66);
            }
            else
            {
                const float middle = static_cast<float>(percentile(p.luma, 0.5));
                double dark_t = 0, bright_t = 0, unused = 0;
                if (!castOf(frame.pixels, usable & (p.luma < middle), dark_t, unused) ||
                    !castOf(frame.pixels, usable & (p.luma >= middle), bright_t, unused) ||
                    !castOf(frame.pixels, usable, temperature, unused))
                    return;
                if (dark_t * bright_t <= 0 || std::min(std::abs(dark_t), std::abs(bright_t)) < 0.22)
                    return;
                temperature = std::clamp(temperature * 0.35, -0.26, 0.26);
                tint = 0;
            }
            temperature = round2(temperature);
            tint = round2(tint);
            if (std::abs(temperature) >= 0.04 || std::abs(tint) >= 0.04)
                take(chain, frame, "white_balance", {{"temperature", temperature}, {"tint", tint}});
        }

        // Black point, white point and midtones in one Levels node. The
        // ends are the picture's own darkest and brightest half percent,
        // within bounds: black never above 0.15, so fog stays fog, and
        // white never below 0.4 (a picture whose brightest part is darker
        // than that is not simply underexposed). The midtone moves the median
        // six tenths of the way to a little under mid-grey.
        // Returns how much the step stretches the tones (1 = not at all):
        // noise is stretched with them.
        double levels(nlohmann::json &chain, Frame &frame)
        {
            const Planes p = planesOf(frame.pixels);
            // Levels maps each channel alone, so a black point taken from
            // luma would crush the weak channel of every dark colour. The
            // lowest channel has a say: at most 2 % of it may go under.
            double black = std::min(percentile(p.luma, 0.005), percentile(p.low, 0.02));
            black = std::clamp(black - 0.005, 0.0, 0.15);
            double white = std::clamp(percentile(p.high, 0.995) + 0.005, 0.4, 1.0);
            if (black < 0.01)
                black = 0;
            if (white > 0.99)
                white = 1;
            const double median = std::clamp((percentile(p.luma, 0.5) - black) / (white - black), 0.02, 0.98);
            const double target = median + 0.6 * (0.45 - median);
            // Levels: out = in^(1/gamma).
            double gamma = std::clamp(std::log(median) / std::log(target), 0.75, 1.5);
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
            cv::Scalar mean, deviation;
            cv::meanStdDev(p.luma, mean, deviation);
            const double spread = std::max(deviation[0], 0.02);
            if (spread >= 0.17)
                return;
            const double low = percentile(p.low, 0.02), high = percentile(p.high, 0.98);
            const double room = std::min(0.5 / std::max(0.5 - low, 1e-3), 0.5 / std::max(high - 0.5, 1e-3)) - 1.0;
            const double amount = round2(std::clamp(std::min((0.2 / spread - 1.0) * 0.6, room), 0.0, 0.3));
            if (amount >= 0.03)
                take(chain, frame, "bright_contrast", {{"contrast", amount}});
        }

        // Colour that is weak is lifted part of the way to an ordinary
        // level, colour that is heavy is eased. A picture with next to no
        // colour is taken for black and white and left alone.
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
            if (s < 0.28)
                amount = std::clamp((0.30 / s - 1.0) * 0.4, 0.0, 0.25);
            else if (s > 0.6)
                amount = -std::clamp((s - 0.6) * 0.5, 0.0, 0.15);
            amount = round2(amount);
            if (std::abs(amount) >= 0.03)
                take(chain, frame, "saturation", {{"amount", amount}});
        }
    }

    nlohmann::json AutoEnhance::plan(const cv::Mat &picture_bgr8, double noise)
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

        whiteBalance(chain, frame);
        const double stretch = levels(chain, frame);
        contrast(chain, frame);
        saturation(chain, frame);

        // Noise, as it will be once the tones are stretched: a picture
        // brightened a lot shows grain that was not worth removing before.
        // Denoise goes to the front of the chain, ahead of the steps that
        // amplify it; it moves none of the measurements above.
        const double seen = noise < 0 ? noise : std::min(1.0, noise * std::max(1.0, stretch / 1.5));
        const bool noisy = seen >= 0.45;
        if (noisy)
        {
            const double luminance = std::round(std::clamp((seen - 0.35) * 0.6, 0.05, 0.4) * 20.0) / 20.0;
            nlohmann::json front = nlohmann::json::array();
            take(front, frame, "denoise", {{"luminance", luminance}, {"color", std::min(0.5, luminance + 0.1)}}, false);
            for (const auto &n : chain)
                front.push_back(n);
            chain = std::move(front);
        }
        // A light sharpen last; lighter on a noisy picture, none on a very
        // noisy one (it would bring the grain back).
        if (seen < 0.8)
        {
            if (noisy)
                take(chain, frame, "sharpen", {{"amount", 0.2}, {"threshold", 0.01}}, false);
            else
                take(chain, frame, "sharpen", {{"amount", 0.35}}, false);
        }
        return chain;
    }

    void AutoEnhance::configure(BaseLoader loader)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_loader = std::move(loader);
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
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            loader = g_loader;
        }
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

        // The photo as the rest of the chain leaves it.
        Frame frame = ChainEngine::fromBgr8(base);
        if (!rest.empty())
        {
            nlohmann::json doc_json = {{"format", AdjustmentDocument::kFormat},
                                       {"version", AdjustmentDocument::kVersion},
                                       {"chain", rest}};
            AdjustmentDocument doc;
            RenderPlan plan;
            if (AdjustmentDocument::parse(doc_json.dump(), doc, error) && doc.compile(ToolRegistry::instance(), plan, error))
            {
                RenderPlan::RenderOptions options;
                options.file_path = file_path;
                plan.render(frame, 0, nullptr, options);
            }
        }
        const SceneSignals signals = SignalService::instance().forFile(file_path);
        nlohmann::json nodes = plan(ChainEngine::toBgr8(frame), signals.value(SceneSignals::kNoise, -1.0));
        if (nodes.empty())
        {
            result.outcome = AdjustmentStore::Outcome::Invalid;
            result.error = "Auto found nothing to correct in this photo.";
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
