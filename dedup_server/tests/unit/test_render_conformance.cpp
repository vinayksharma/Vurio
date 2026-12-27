// PIPE-COMPILE-1 §9: the published render vectors.
//
// spec/pipeline/v1/render_conformance.json holds small pictures, a
// pipeline for each and the picture that must come out. An engine conforms
// when every value is within the file's tolerance (1/1024 of the encoded
// range): a tolerance, not bit equality, so another engine (a GPU, another
// platform) may compile a pipeline differently.
//
// The vectors are made by this test: VURIO_UPDATE_SPEC=1 writes the file
// from the list below, and without it the file is checked against this
// engine. From the first release on an existing vector is never edited
// (SPEC-3 rule 5); until then a change of the maths rewrites them.
#include "adjustments/adjustment_document.hpp"
#include "adjustments/chain_engine.hpp"
#include "adjustments/lut3d.hpp"
#include "adjustments/pipeline_graph.hpp"
#include "adjustments/render_plan.hpp"
#include "adjustments/tool_registry.hpp"
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <map>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <set>
#include <sstream>

using namespace MediaDedup::Adjustments;
using json = nlohmann::json;

namespace
{
    constexpr int kSide = 16;
    constexpr double kTolerance = 1.0 / 1024.0;

    std::string vectorsPath() { return std::string(VURIO_SPEC_DIR) + "/pipeline/v1/render_conformance.json"; }

    double round5(double v) { return std::round(v * 1e5) / 1e5; }

    // The pictures, as linear R, G, B triples, row by row. `ramp` stays
    // inside 0..1; `wide` goes below black and above white, as a frame
    // between two steps may.
    json picture(const std::string &kind)
    {
        json rows = json::array();
        for (int y = 0; y < kSide; ++y)
            for (int x = 0; x < kSide; ++x)
            {
                const double u = x / double(kSide - 1), v = y / double(kSide - 1);
                double r, g, b;
                if (kind == "wide")
                {
                    r = -0.15 + 1.5 * u;
                    g = -0.05 + 1.3 * v;
                    b = 0.5 + 0.7 * std::sin(6.0 * u + 4.0 * v);
                }
                else
                {
                    // A ramp each way, a patch of strong colour and a
                    // bright spot, so tonal tools, colour tools, masks and
                    // spatial tools all have something to act on.
                    r = 0.02 + 0.9 * u * u;
                    g = 0.02 + 0.8 * v * v;
                    b = 0.05 + 0.5 * (1 - u) * v;
                    if (x >= 10 && x < 14 && y >= 2 && y < 6)
                    {
                        r = 0.95;
                        g = 0.9;
                        b = 0.85;
                    }
                    if (x >= 2 && x < 5 && y >= 9 && y < 13)
                    {
                        r = 0.05;
                        g = 0.45;
                        b = 0.1;
                    }
                }
                rows.push_back(round5(r));
                rows.push_back(round5(g));
                rows.push_back(round5(b));
            }
        return rows;
    }

    json node(const std::string &id, const std::string &tool, json params)
    {
        params["version"] = tool == "white_balance" ? 2 : 1;
        return {{"id", id}, {"tool", tool}, {"params", params}};
    }

    json lane(const std::string &id, const std::string &source, json mask_params, json steps, const std::string &blend = "normal",
              double strength = 1.0)
    {
        return {{"id", id},
                {"name", id},
                {"mask", {{"components", json::array({{{"source", source}, {"params", mask_params}}})}, {"feather", 0.0}}},
                {"steps", steps},
                {"merge", {{"blend", blend}, {"strength", strength}}}};
    }

    json split(const std::string &id, json lanes) { return {{"id", id}, {"tool", "split"}, {"lanes", lanes}}; }

    struct Case
    {
        std::string name;
        std::string says;
        std::string input;
        json chain;
        json luts = nullptr; // CATCHUP-7: the tables the chain's LUT steps name, as a pipeline file carries them
    };

    // A 3D table as `.cube` text, its entries from a function of the grid
    // point, written with four decimals so that the text is the table.
    std::string cubeText(int n, const char *head, const std::function<void(double r, double g, double b, double *out)> &f)
    {
        std::string text = "LUT_3D_SIZE " + std::to_string(n) + "\n" + head;
        char line[64];
        for (int b = 0; b < n; ++b)
            for (int g = 0; g < n; ++g)
                for (int r = 0; r < n; ++r)
                {
                    double out[3];
                    f(r / double(n - 1), g / double(n - 1), b / double(n - 1), out);
                    std::snprintf(line, sizeof(line), "%.4f %.4f %.4f\n", out[0], out[1], out[2]);
                    text += line;
                }
        return text;
    }

    // One LUT case: the table goes into the vector under its id, which is
    // what the step names.
    Case lutCase(const std::string &name, const std::string &says, const std::string &input, const std::string &cube)
    {
        std::string error;
        const auto table = Lut3D::parseCube(cube, error);
        EXPECT_NE(table, nullptr) << error;
        const std::string id = table ? table->id() : std::string();
        Case c{name, says, input, json::array({{{"id", "n1"}, {"tool", "lut"}, {"params", {{"version", 1}, {"lut", id}}}}})};
        c.luts = json{{id, {{"name", name}, {"cube", cube}}}};
        return c;
    }

    // Makes a vector's tables known to the engine and gives the pipeline's
    // steps the ids they are known by (a file may key them as it likes).
    bool knowLuts(const json &luts, json &pipeline, std::string &error)
    {
        if (!luts.is_object())
            return true;
        std::map<std::string, std::string> known_as;
        for (const auto &[key, value] : luts.items())
        {
            const auto table = Lut3D::parseCube(value.value("cube", std::string()), error);
            if (!table)
                return false;
            known_as[key] = LutLibrary::instance().put(table);
        }
        LutRefs::rename(pipeline, known_as);
        return true;
    }

    std::vector<Case> cases()
    {
        std::vector<Case> out;
        // One per tool at two settings.
        const json curve_a = {{"rgb", json::array({json::array({0, 0.05}), json::array({0.5, 0.42}), json::array({1, 0.97})})}};
        const json curve_b = {{"red", json::array({json::array({0, 0}), json::array({0.5, 0.6}), json::array({1, 1})})},
                              {"blue", json::array({json::array({0, 0.1}), json::array({1, 0.9})})}};
        const std::vector<std::pair<std::string, std::vector<json>>> tools = {
            {"exposure", {{{"ev", 1.0}}, {{"ev", -1.5}}}},
            {"bright_contrast", {{{"brightness", 0.1}, {"contrast", 0.3}}, {{"brightness", -0.05}, {"contrast", -0.4}}}},
            {"white_balance", {{{"temperature", 0.3}, {"tint", 0.1}}, {{"temperature", -0.5}, {"tint", -0.2}}}},
            {"saturation", {{{"amount", 0.5}}, {{"amount", -1.0}}}},
            {"hue", {{{"degrees", 40}}, {{"degrees", -120}}}},
            {"monochrome",
             {{{"preset", "red_filter"}},
              {{"preset", "custom"}, {"red", 0.3}, {"green", 0.3}, {"blue", 0.4}, {"tint_hue", 40}, {"tint_amount", 0.5}}}},
            {"color_filter", {{{"hue", 30}, {"saturation", 0.6}, {"density", 0.5}}, {{"hue", 200}, {"saturation", 1.0}, {"density", 1.0}}}},
            {"gamma", {{{"gamma", 2.0}}, {{"gamma", 0.5}}}},
            {"levels", {{{"in_black", 0.1}, {"in_white", 0.8}, {"gamma", 1.3}}, {{"out_black", 0.1}, {"out_white", 0.9}, {"gamma", 0.7}}}},
            {"curves", {curve_a, curve_b}},
            {"channel_mixer",
             {{{"red_r", 0.8}, {"red_g", 0.2}}, {{"blue_b", 1.2}, {"blue_r", -0.2}, {"green_g", 0.9}, {"green_b", 0.1}}}},
            {"color_grade",
             {{{"shadows_hue", 210}, {"shadows_amount", 0.5}, {"highlights_hue", 45}, {"highlights_amount", 0.4}},
              {{"midtones_amount", 0.3}, {"midtones_lum", 0.3}, {"balance", 0.5}}}},
            {"hsl", {{{"red_sat", -0.5}, {"green_hue", 20}}, {{"blue_lum", 0.3}, {"orange_sat", 0.4}, {"green_sat", -0.6}}}},
            {"vignette", {{{"amount", 0.5}}, {{"amount", -0.4}, {"midpoint", 0.3}, {"roundness", 1.0}, {"feather", 0.3}}}},
            {"blur", {{{"radius", 0.08}}, {{"radius", 0.05}, {"linear", false}}}},
            {"sharpen", {{{"amount", 1.0}, {"radius", 0.01}}, {{"amount", 2.0}, {"radius", 0.0025}, {"threshold", 0.002}}}},
            {"denoise", {{{"luminance", 0.5}}, {{"luminance", 0.2}, {"color", 0.8}}}},
            {"clarity", {{{"amount", 0.5}, {"radius", 0.1}}, {{"amount", -0.5}, {"radius", 0.05}}}},
            {"dehaze", {{{"amount", 0.5}}, {{"amount", -0.5}}}},
            {"local_tone",
             {{{"shadows", 0.8}, {"highlights", -0.6}, {"radius", 0.1}}, {{"shadows", -0.4}, {"whites", 0.5}, {"blacks", 0.5}}}},
            {"texture", {{{"amount", 0.8}, {"radius", 0.03}}, {{"amount", -1.0}, {"radius", 0.03}}}},
            {"grain", {{{"amount", 0.5}, {"size", 0.02}}, {{"amount", 1.0}, {"size", 0.01}, {"color", 0.5}}}},
            {"luma_key", {{{"threshold", 0.5}}, {{"keep", "shadows"}, {"key", "luminance"}, {"threshold", 0.4}, {"softness", 0.2}}}},
            {"crop", {{{"left", 0.25}, {"top", 0.25}, {"width", 0.5}, {"height", 0.5}}, {{"left", 0.0}, {"top", 0.5}, {"width", 1.0}, {"height", 0.5}}}},
            {"perspective", {{{"vertical", 0.4}}, {{"horizontal", -0.3}, {"auto_fill", false}}}},
            {"lens",
             {{{"distortion", -0.1}, {"vignetting", 0.6}, {"vignetting_r4", -0.2}},
              {{"distortion", 0.08}, {"distortion_r3", 0.02}, {"fill", false}, {"ca_red", 0.02}, {"ca_blue_edge", -0.02}}}},
        };
        for (const auto &[tool, settings] : tools)
            for (size_t i = 0; i < settings.size(); ++i)
                out.push_back({tool + (i == 0 ? "/a" : "/b"), "The tool alone.", "ramp", json::array({node("n1", tool, settings[i])})});
        out.push_back({"rotate/a", "A quarter turn moves whole pixels.", "ramp", json::array({node("n1", "rotate", {{"quarter_turns", 1}})})});
        out.push_back({"rotate/b", "A straighten and the crop that must follow it: one resampling, Lanczos-4, on linear values.", "ramp",
                       json::array({node("n1", "rotate", {{"angle", 10.0}}),
                                    node("n2", "crop", {{"left", 0.25}, {"top", 0.25}, {"width", 0.5}, {"height", 0.5}})})});

        // One per blend mode: a step blended onto its own input. The step
        // darkens the dark half and brightens the bright half, so a mode
        // that keeps the darker or the lighter of the two has both.
        for (const std::string &mode : RenderPlan::blendModes())
        {
            if (mode == "normal")
                continue;
            json n = node("n1", "bright_contrast", {{"brightness", 0.05}, {"contrast", 0.6}});
            n["blend"] = mode;
            out.push_back({"blend/" + mode,
                           mode == "linear_add" ? "Light added to light." : "The blend is taken on encoded values clipped to 0..1.", "ramp",
                           json::array({n})});
        }
        // Strength below 1.
        {
            json a = node("n1", "saturation", {{"amount", 1.0}});
            a["strength"] = 0.5;
            out.push_back({"strength/matrix", "in + s·(f(in) − in) on linear values: half the saturation.", "ramp", json::array({a})});
            json b = node("n1", "curves", curve_a);
            b["strength"] = 0.3;
            out.push_back({"strength/curve", "The mix of a curve is taken on encoded values.", "ramp", json::array({b})});
            json c = node("n1", "sharpen", {{"amount", 2.0}, {"radius", 0.01}});
            c["strength"] = 0.5;
            c["blend"] = "screen";
            out.push_back({"strength/blend", "A blend, then half of it.", "ramp", json::array({c})});
        }
        // Lanes.
        const json bright = {{"lo", 0.5}, {"hi", 1.0}, {"knee", 0.2}};
        const json left = {{"x0", 0.2}, {"y0", 0.5}, {"x1", 0.8}, {"y1", 0.5}};
        out.push_back({"lanes/luminance", "A luminance mask reads encoded values; the lane is merged on linear values.", "ramp",
                       json::array({split("s1", json::array({lane("la", "luminance", bright, json::array({node("n1", "exposure", {{"ev", -1.0}})}))}))})});
        out.push_back({"lanes/two", "Both lanes start from the split's input; the second is merged over the first.", "ramp",
                       json::array({split("s1", json::array({lane("la", "linear", left, json::array({node("n1", "exposure", {{"ev", 1.0}})})),
                                                             lane("lb", "luminance", bright, json::array({node("n2", "saturation", {{"amount", -1.0}})}),
                                                                  "multiply", 0.8)}))})});
        out.push_back({"lanes/nested", "A lane inside a lane reaches only where its parent does.", "ramp",
                       json::array({node("n0", "exposure", {{"ev", 0.3}}),
                                    split("s1", json::array({lane("la", "luminance", bright,
                                                                  json::array({split("s2", json::array({lane("lb", "linear", left,
                                                                                                             json::array({node("n1", "hue", {{"degrees", 90}})}))}))}))}))})});
        out.push_back({"lanes/linear_add", "A lane of blurred highlights added as light (a glow).", "ramp",
                       json::array({split("s1", json::array({lane("la", "luminance", bright,
                                                                  json::array({node("n1", "blur", {{"radius", 0.1}}), node("n2", "color_filter", {{"hue", 20}, {"saturation", 1.0}, {"density", 1.0}})}),
                                                                  "linear_add", 0.6)}))})});
        // The single clip.
        out.push_back({"clip/nothing", "No step: values below black and above white are clipped once, on the way out.", "wide", json::array()});
        out.push_back({"clip/leaves-and-returns", "Three stops up and three down: nothing between two steps is clipped, so the picture comes back.",
                       "ramp", json::array({node("n1", "exposure", {{"ev", 3.0}}), node("n2", "exposure", {{"ev", -3.0}})})});
        out.push_back({"clip/at-the-end", "Two stops up: what is above white when the chain ends is clipped there.", "ramp",
                       json::array({node("n1", "exposure", {{"ev", 2.0}})})});
        out.push_back({"clip/wide-through-colour", "Matrices and an affine pass values outside 0..1 on.", "wide",
                       json::array({node("n1", "saturation", {{"amount", 0.5}}), node("n2", "bright_contrast", {{"contrast", -0.3}}),
                                    node("n3", "white_balance", {{"temperature", 0.2}})})});
        out.push_back({"clip/curve-reads-0-1", "A curve clips its own input: what is outside 0..1 reads the curve's ends.", "wide",
                       json::array({node("n1", "curves", curve_a)})});
        // CATCHUP-7: the 3D LUT. A two-point table (every colour is between
        // its eight corners) and a three-point one with a domain narrower
        // than 0..1 and entries beyond it, on the picture that leaves 0..1.
        out.push_back(lutCase("lut/a", "The table is read with encoded values, trilinear between its points.", "ramp",
                              cubeText(2, "", [](double r, double g, double b, double *o) {
                                  o[0] = 0.1 + 0.8 * r;
                                  o[1] = 0.9 * g + 0.1 * b;
                                  o[2] = 1.0 - 0.8 * b;
                              })));
        out.push_back(lutCase("lut/b",
                              "The input is clipped to the table's domain; an entry outside 0..1 is kept until the chain's one clip.",
                              "wide",
                              cubeText(3, "DOMAIN_MIN 0.1 0.1 0.1\nDOMAIN_MAX 0.9 0.9 0.9\n", [](double r, double g, double b, double *o) {
                                  o[0] = 1.1 * std::sqrt(r) - 0.05;
                                  o[1] = g * g + 0.2 * r * (1.0 - b);
                                  o[2] = 0.3 + 0.9 * b * (1.0 - 0.5 * g);
                              })));
        return out;
    }

    // The picture a pipeline leaves, as the file stores it: encoded
    // values after the one clip, R, G, B, row by row.
    bool render(const json &input, const json &given, json &output, int &width, int &height, std::string &error,
                bool optimise = true, const json &luts = nullptr)
    {
        json pipeline = given;
        if (!knowLuts(luts, pipeline, error))
            return false;
        json chain;
        if (!PipelineGraph::toChain(pipeline, chain, error))
            return false;
        AdjustmentDocument doc;
        const json text = {{"format", "vurio-adjustments"}, {"version", 2}, {"chain", chain}};
        if (!AdjustmentDocument::parse(text.dump(), doc, error))
            return false;
        RenderPlan plan;
        if (!doc.compile(ToolRegistry::instance(), plan, error))
            return false;
        Frame f;
        f.pixels = cv::Mat(kSide, kSide, CV_32FC3);
        for (int i = 0; i < kSide * kSide; ++i)
            f.pixels.at<cv::Vec3f>(i / kSide, i % kSide) =
                cv::Vec3f(input[3 * i + 2].get<float>(), input[3 * i + 1].get<float>(), input[3 * i].get<float>());
        f.domain = Frame::Domain::Linear;
        f.resetAffine();
        RenderPlan::RenderOptions options;
        options.optimise = optimise;
        plan.render(f, 0, nullptr, options);
        ChainEngine::ensure(f, Frame::Domain::Encoded);
        width = f.width();
        height = f.height();
        output = json::array();
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
            {
                const cv::Vec3f p = f.pixels.at<cv::Vec3f>(y, x);
                for (int c : {2, 1, 0})
                    output.push_back(round5(std::min(1.0f, std::max(0.0f, p[c]))));
            }
        return true;
    }

    json build()
    {
        json file;
        file["format"] = "vurio-render-conformance";
        file["version"] = 1;
        file["working_space"] = ChainEngine::kWorkingSpace;
        file["tolerance"] = kTolerance;
        file["about"] = "Render vectors of the pipeline specification (rendering.md). `input` is a picture of `width` x `height` "
                        "linear values, R, G, B, row by row; `pipeline` is the graph of one pipeline; `output` is what it leaves, as "
                        "encoded values after the one clip, `output_width` x `output_height`. A vector whose pipeline has LUT steps "
                        "carries the tables they name in `luts`, as a pipeline file does. An engine conforms when every value "
                        "of every vector is within `tolerance`.";
        file["vectors"] = json::array();
        for (const Case &c : cases())
        {
            json v;
            v["name"] = c.name;
            v["says"] = c.says;
            v["width"] = kSide;
            v["height"] = kSide;
            v["input"] = picture(c.input);
            v["pipeline"] = PipelineGraph::fromChain(c.chain);
            if (c.luts.is_object())
                v["luts"] = c.luts;
            json output;
            int w = 0, h = 0;
            std::string error;
            EXPECT_TRUE(render(v["input"], v["pipeline"], output, w, h, error, true, c.luts)) << c.name << ": " << error;
            v["output_width"] = w;
            v["output_height"] = h;
            v["output"] = output;
            file["vectors"].push_back(v);
        }
        return file;
    }

    // One vector a line would be a megabyte of digits a line; a number
    // array is written on one line, everything else indented.
    std::string write(const json &j, int depth = 0)
    {
        const std::string pad(static_cast<size_t>(depth) * 2, ' ');
        if (j.is_array() && !j.empty() && j[0].is_number())
            return j.dump();
        std::ostringstream out;
        if (j.is_object() && depth < 3)
        {
            out << "{\n";
            size_t i = 0;
            for (auto it = j.begin(); it != j.end(); ++it, ++i)
                out << pad << "  " << json(it.key()).dump() << ": " << write(it.value(), depth + 1) << (i + 1 < j.size() ? ",\n" : "\n");
            out << pad << "}";
            return out.str();
        }
        if (j.is_array() && depth < 2)
        {
            out << "[\n";
            for (size_t i = 0; i < j.size(); ++i)
                out << pad << "  " << write(j[i], depth + 1) << (i + 1 < j.size() ? ",\n" : "\n");
            out << pad << "]";
            return out.str();
        }
        return j.dump();
    }
}

TEST(RenderConformance, TheEngineRendersEveryPublishedVector)
{
    if (std::getenv("VURIO_UPDATE_SPEC"))
    {
        std::ofstream(vectorsPath()) << write(build()) << "\n";
    }
    std::ifstream in(vectorsPath());
    ASSERT_TRUE(in.good()) << vectorsPath() << " is missing: run this test once with VURIO_UPDATE_SPEC=1";
    const json file = json::parse(in, nullptr, false);
    ASSERT_TRUE(file.is_object());
    EXPECT_EQ(file.value("working_space", ""), ChainEngine::kWorkingSpace);
    const double tolerance = file.value("tolerance", 0.0);
    EXPECT_DOUBLE_EQ(tolerance, kTolerance);
    for (const json &v : file["vectors"])
    {
        const std::string name = v.value("name", "");
        ASSERT_EQ(v["input"].size(), static_cast<size_t>(3 * kSide * kSide)) << name;
        json output;
        int w = 0, h = 0;
        std::string error;
        ASSERT_TRUE(render(v["input"], v["pipeline"], output, w, h, error, true, v.value("luts", json()))) << name << ": " << error;
        EXPECT_EQ(w, v.value("output_width", 0)) << name;
        EXPECT_EQ(h, v.value("output_height", 0)) << name;
        ASSERT_EQ(output.size(), v["output"].size()) << name;
        double worst = 0;
        for (size_t i = 0; i < output.size(); ++i)
            worst = std::max(worst, std::fabs(output[i].get<double>() - v["output"][i].get<double>()));
        EXPECT_LE(worst, tolerance) << name;
    }
}

TEST(RenderConformance, TheVectorsCoverEveryToolEveryBlendAndTheClip)
{
    std::ifstream in(vectorsPath());
    ASSERT_TRUE(in.good());
    const json file = json::parse(in, nullptr, false);
    std::set<std::string> names;
    for (const json &v : file["vectors"])
        names.insert(v.value("name", ""));
    // The file is what this test's list makes: a tool or a case added
    // here and not written out would otherwise go unpublished.
    std::set<std::string> listed;
    for (const Case &c : cases())
        listed.insert(c.name);
    EXPECT_EQ(names, listed) << "run TheEngineRendersEveryPublishedVector once with VURIO_UPDATE_SPEC=1";
    EXPECT_EQ(listed.size(), cases().size()) << "two cases share a name";

    for (const AdjustmentTool *tool : ToolRegistry::instance().tools())
    {
        EXPECT_TRUE(names.count(tool->id() + "/a")) << tool->id() << " has no vector";
        EXPECT_TRUE(names.count(tool->id() + "/b")) << tool->id() << " has one setting only";
    }
    for (const std::string &mode : RenderPlan::blendModes())
        if (mode != "normal")
            EXPECT_TRUE(names.count("blend/" + mode)) << mode;
}

TEST(RenderConformance, AVectorChangesThePictureAndTheClipHolds)
{
    // A vector whose pipeline did nothing would hold an engine to nothing.
    std::ifstream in(vectorsPath());
    ASSERT_TRUE(in.good());
    const json file = json::parse(in, nullptr, false);
    for (const json &v : file["vectors"])
    {
        const std::string name = v.value("name", "");
        for (const json &value : v["output"])
        {
            ASSERT_GE(value.get<double>(), 0.0) << name;
            ASSERT_LE(value.get<double>(), 1.0) << name;
        }
        if (name == "clip/nothing" || name == "clip/leaves-and-returns")
            continue;
        json untouched;
        int w = 0, h = 0;
        std::string error;
        ASSERT_TRUE(render(v["input"], PipelineGraph::fromChain(json::array()), untouched, w, h, error)) << error;
        if (untouched.size() != v["output"].size())
            continue; // another canvas
        double change = 0;
        for (size_t i = 0; i < untouched.size(); ++i)
            change = std::max(change, std::fabs(untouched[i].get<double>() - v["output"][i].get<double>()));
        EXPECT_GT(change, 4 * kTolerance) << name << " leaves the picture as it was";
    }
    // Three stops up and down again is the picture that went in.
    for (const json &v : file["vectors"])
        if (v.value("name", "") == "clip/leaves-and-returns")
        {
            json untouched;
            int w = 0, h = 0;
            std::string error;
            ASSERT_TRUE(render(v["input"], PipelineGraph::fromChain(json::array()), untouched, w, h, error)) << error;
            for (size_t i = 0; i < untouched.size(); ++i)
                ASSERT_NEAR(untouched[i].get<double>(), v["output"][i].get<double>(), 2e-5);
        }
}

TEST(RenderConformance, TheUnmergedPlanConformsToo)
{
    // The tolerance is there so that an engine may compile a pipeline
    // another way. This engine's own other way (nothing merged: every op
    // on its own, every lane with its fork, every geometry node with its
    // own resampling) is held to the same vectors.
    std::ifstream in(vectorsPath());
    ASSERT_TRUE(in.good());
    const json file = json::parse(in, nullptr, false);
    for (const json &v : file["vectors"])
    {
        const std::string name = v.value("name", "");
        json output;
        int w = 0, h = 0;
        std::string error;
        ASSERT_TRUE(render(v["input"], v["pipeline"], output, w, h, error, /*optimise=*/false, v.value("luts", json())))
            << name << ": " << error;
        ASSERT_EQ(output.size(), v["output"].size()) << name;
        double worst = 0;
        for (size_t i = 0; i < output.size(); ++i)
            worst = std::max(worst, std::fabs(output[i].get<double>() - v["output"][i].get<double>()));
        EXPECT_LE(worst, kTolerance) << name;
    }
}
