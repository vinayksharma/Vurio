#include "adjustments/tool_help.hpp"
#include "adjustments/adjustment_document.hpp"
#include "adjustments/pipeline_schema.hpp"
#include "adjustments/recipe_calls.hpp"

#include "adjustments/blend.hpp"
#include "adjustments/condition.hpp"
#include "adjustments/drivers.hpp"
#include "adjustments/masks.hpp"
#include "adjustments/pipeline_graph.hpp"
#include "adjustments/recipe_store.hpp"
#include "adjustments/scene_signals.hpp"
#include "adjustments/tool_registry.hpp"

namespace MediaDedup::Adjustments::PipelineSchema
{
    namespace
    {
        using json = nlohmann::ordered_json;

        json refTo(const std::string &name) { return json{{"$ref", "#/$defs/" + name}}; }

        // `help`: what the parameter does, in words (ToolHelp).
        json paramSchema(const ParamSpec &p, const std::string &help)
        {
            json s = json::object();
            if (!p.label.empty())
                s["title"] = p.label;
            if (!help.empty())
                s["description"] = help;
            switch (p.kind)
            {
            case ParamSpec::Kind::Number:
                s["type"] = "number";
                s["minimum"] = p.min;
                s["maximum"] = p.max;
                s["default"] = p.def;
                break;
            case ParamSpec::Kind::Integer:
                s["type"] = "integer";
                s["minimum"] = static_cast<long long>(p.min);
                s["maximum"] = static_cast<long long>(p.max);
                s["default"] = static_cast<long long>(p.def);
                break;
            case ParamSpec::Kind::Enum:
                s["enum"] = p.options;
                s["default"] = p.default_option;
                break;
            case ParamSpec::Kind::Bool:
                s["type"] = "boolean";
                s["default"] = p.def != 0;
                break;
            case ParamSpec::Kind::Text:
                s["type"] = "string";
                s["default"] = p.default_option;
                break;
            case ParamSpec::Kind::Curve:
                s["type"] = "array";
                s["minItems"] = 2;
                s["maxItems"] = ParamSpec::kCurveMaxPoints;
                s["items"] = refTo("point");
                break;
            case ParamSpec::Kind::Strokes:
                s["type"] = "array";
                s["maxItems"] = ParamSpec::kStrokesMax;
                s["items"] = json{{"type", "object"}};
                break;
            }
            return s;
        }

        // `params` of a tool or a mask source: its parameters and a version.
        json paramsSchema(const ToolDescriptor &d, bool mask = false)
        {
            json properties = json::object();
            properties["version"] = json{{"type", "integer"}, {"minimum", 1}, {"maximum", d.version}};
            for (const ParamSpec &p : d.params)
                properties[p.id] = paramSchema(p, mask ? ToolHelp::maskParam(d.id, p.id) : ToolHelp::param(d.id, p.id));
            return json{{"type", "object"}, {"properties", properties}, {"additionalProperties", false}};
        }

        // `drivers` of a tool node: its numeric parameters, and the node's strength.
        json driversSchema(const ToolDescriptor &d, bool strength)
        {
            json properties = json::object();
            for (const ParamSpec &p : d.params)
                if (p.kind == ParamSpec::Kind::Number || p.kind == ParamSpec::Kind::Integer)
                    properties[p.id] = refTo("driver");
            if (strength)
                properties[Drivers::kStrength] = refTo("driver");
            return json{{"type", "object"}, {"properties", properties}, {"additionalProperties", false}};
        }

        json toolNode(const ToolDescriptor &d)
        {
            const bool geometry = d.category == ToolCategory::Geometry;
            json properties = json::object();
            properties["id"] = refTo("id");
            properties["tool"] = json{{"const", d.id}};
            properties["enabled"] = json{{"type", "boolean"}, {"default", true}};
            properties["when"] = refTo("condition");
            properties["params"] = paramsSchema(d);
            if (!geometry)
            {
                properties["strength"] = refTo("strength");
                if (d.category == ToolCategory::Layer)
                    properties["blend"] = refTo("blend");
            }
            properties["drivers"] = driversSchema(d, !geometry);
            json s = json::object();
            s["title"] = d.label;
            {
                std::string text = ToolHelp::tool(d.id);
                if (!text.empty())
                    text += " ";
                text += std::string("(A ") + categoryName(d.category) + " tool" +
                        (d.lane_allowed ? "" : "; not allowed in a branch") + ".)";
                s["description"] = text;
            }
            s["type"] = "object";
            // `id` is required of a pipeline file's nodes (edges name them),
            // not of a chain's: the server gives a step an id when it has none.
            s["required"] = json::array({"tool"});
            s["properties"] = properties;
            return s;
        }
    }

    nlohmann::ordered_json generate()
    {
        json defs = json::object();
        defs["id"] = json{{"type", "string"},
                          {"minLength", 1},
                          {"not", json{{"enum", json::array({"in", "out"})}}},
                          {"description", "Unique within the pipeline. Only says what connects to what."}};
        defs["condition"] = json{
            {"type", "string"},
            {"description", std::string("A CEL expression that returns a bool, in the environment ") +
                                ConditionEngine::kEnvironmentName +
                                " (environment.yaml). When it is false for a photo the step is switched off."}};
        defs["strength"] = json{{"type", "number"}, {"minimum", 0}, {"maximum", 1}, {"default", 1}};
        if (!ToolHelp::mergeStrength().empty())
            defs["strength"]["description"] = ToolHelp::mergeStrength();
        defs["blend"] = json{{"enum", Blend::modes()}, {"default", "normal"}};
        {
            std::string text;
            for (const std::string &mode : Blend::modes())
                if (!ToolHelp::blendMode(mode).empty())
                    text += (text.empty() ? "" : " ") + mode + ": " + ToolHelp::blendMode(mode);
            if (!text.empty())
                defs["blend"]["description"] = text;
        }
        defs["point"] = json{{"type", "array"},
                             {"minItems", 2},
                             {"maxItems", 2},
                             {"items", json{{"type", "number"}}}};

        json signal_ids = json::array();
        for (const SignalSpec &spec : SceneSignals::catalogue())
            signal_ids.push_back(spec.id);
        std::string signal_help;
        for (const SignalSpec &spec : SceneSignals::catalogue())
            if (!ToolHelp::signal(spec.id).empty())
                signal_help += (signal_help.empty() ? "" : " ") + spec.id + ": " + ToolHelp::signal(spec.id);
        const json points = json{{"type", "array"},
                                 {"minItems", 1},
                                 {"maxItems", Drivers::kMaxPoints},
                                 {"items", refTo("point")}};
        const json parameter_id = json{{"type", "string"}, {"pattern", "^[a-z][a-z0-9_]{0,31}$"}};
        // CAP-1b: what a parameter is. In a pipeline file the pipeline's
        // `parameters` list holds it, with its id; in a chain each driver
        // that follows the parameter carries it as `declaration`.
        const json declaration_properties = json{
            {"label", json{{"type", "string"}, {"description", "The name shown to the user; the id when left out."}}},
            {"min", json{{"type", "number"}}},
            {"max", json{{"type", "number"}, {"description", "Above min."}}},
            {"default", json{{"type", "number"}, {"description", "Within min and max."}}},
            {"description", json{{"type", "string"}}}};
        defs["parameter_declaration"] = json{{"type", "object"},
                                             {"required", json::array({"min", "max", "default"})},
                                             {"properties", declaration_properties},
                                             {"additionalProperties", false}};
        json parameter_properties = declaration_properties;
        parameter_properties["id"] = parameter_id;
        defs["parameter"] = json{
            {"type", "object"},
            {"description", "A knob the recipe exposes. A step's value follows it through a driver that names its id."},
            {"required", json::array({"id", "min", "max", "default"})},
            {"properties", parameter_properties},
            {"additionalProperties", false}};
        defs["driver"] = json{
            {"description", "The value follows a scene signal or a recipe parameter: linear between the points, "
                            "held outside them."},
            {"oneOf",
             json::array({json{{"type", "object"},
                               {"title", "Follows a scene signal"},
                               {"required", json::array({"signal", "points"})},
                               {"properties", json{{"signal", json{{"enum", signal_ids}, {"description", signal_help}}}, {"points", points}}},
                               {"additionalProperties", false}},
                          json{{"type", "object"},
                               {"title", "Follows a recipe parameter"},
                               {"description",
                                "In a pipeline file `param` names one of the pipeline's `parameters`. In a chain "
                                "the driver carries the parameter's `declaration` and, on a photograph, the "
                                "`value` the knob stands at (the default when left out)."},
                               {"required", json::array({"param", "points"})},
                               {"properties", json{{"param", parameter_id},
                                                   {"points", points},
                                                   {"declaration", refTo("parameter_declaration")},
                                                   {"value", json{{"type", "number"}}}}},
                               {"additionalProperties", false}}})}};

        json components = json::array();
        for (const MaskSource *source : MaskRegistry::instance().sources())
        {
            const ToolDescriptor &d = source->descriptor();
            components.push_back(json{{"title", d.label},
                                      {"description", ToolHelp::mask(d.id)},
                                      {"type", "object"},
                                      {"required", json::array({"source"})},
                                      {"properties", json{{"source", json{{"const", d.id}}},
                                                          {"version", json{{"type", "integer"}}},
                                                          {"op", json{{"enum", json::array({"add", "subtract", "intersect"})},
                                                                      {"description", ToolHelp::maskField("op")}}},
                                                          {"params", paramsSchema(d, true)}}}});
        }
        defs["mask"] = json{{"type", "object"},
                            {"description", "Where a branch applies. No components: everywhere."},
                            {"properties", json{{"components", json{{"type", "array"}, {"items", json{{"oneOf", components}}}}},
                                                {"invert", json{{"type", "boolean"}, {"default", false},
                                                                {"description", ToolHelp::maskField("invert")}}},
                                                {"feather", json{{"type", "number"}, {"minimum", 0}, {"maximum", 0.5},
                                                                 {"description", ToolHelp::maskField("feather")}}}}}};

        defs["choose"] = json{
            {"enum", json::array({"first"})},
            {"description", "Among the branches of one fork that carry this, only the first whose condition holds "
                            "is applied; one with no condition always holds."}};

        defs["merge_node"] = json{
            {"title", "Merge"},
            {"description", "Blends a branch (the \"layer\" input) onto the picture (the default input), through the mask."},
            {"type", "object"},
            {"required", json::array({"id", "merge"})},
            {"properties",
             json{{"id", refTo("id")},
                  {"name", json{{"type", "string"}}},
                  {"enabled", json{{"type", "boolean"}, {"default", true}}},
                  {"when", refTo("condition")},
                  {"choose", refTo("choose")},
                  {"mask", refTo("mask")},
                  {"merge", json{{"type", "object"},
                                 {"properties", json{{"blend", refTo("blend")}, {"strength", refTo("strength")}}},
                                 {"additionalProperties", false}}},
                  {"drivers", json{{"type", "object"},
                                   {"properties", json{{Drivers::kStrength, refTo("driver")}}},
                                   {"additionalProperties", false}}}}}};

        json node_kinds = json::array();
        std::string split_id = "split";
        for (const AdjustmentTool *tool : ToolRegistry::instance().tools())
        {
            const ToolDescriptor &d = tool->descriptor();
            if (d.category == ToolCategory::Split)
                split_id = d.id;
            if (d.category == ToolCategory::Split || d.category == ToolCategory::Mask)
                continue; // a split is written as edges; a mask belongs to a merge
            defs["tool_" + d.id] = toolNode(d);
            node_kinds.push_back(refTo("tool_" + d.id));
        }

        // CAP-1b: a step that runs another recipe. Named as a tool, though
        // it is not in the registry: it is expanded when the recipe is applied.
        defs["tool_recipe"] = json{
            {"title", "Run a recipe"},
            {"description", "Runs the recipe of that name from the reader's library at this point, with its "
                            "parameters at the given values (the rest at their defaults). Its geometry is left out."},
            {"type", "object"},
            {"required", json::array({"tool", "params"})},
            {"properties",
             json{{"id", refTo("id")},
                  {"tool", json{{"const", RecipeCalls::kTool}}},
                  {"enabled", json{{"type", "boolean"}, {"default", true}}},
                  {"when", refTo("condition")},
                  {"params", json{{"type", "object"},
                                  {"required", json::array({"name"})},
                                  {"properties",
                                   json{{"version", json{{"type", "integer"}, {"minimum", 1}, {"maximum", RecipeCalls::kVersion}}},
                                        {"name", json{{"type", "string"}, {"minLength", 1}}},
                                        {"values", json{{"type", "object"}, {"additionalProperties", json{{"type", "number"}}}}}}},
                                  {"additionalProperties", false}}}}}};
        node_kinds.push_back(refTo("tool_recipe"));

        // SPEC-2 (spec/api/v1): the chain and the document, the two shapes
        // the API carries as JSON text. A chain holds the same tool nodes
        // as a pipeline file; where the file has edges and merge nodes, a
        // chain has a split node holding its branches ("lanes").
        json chain_kinds = node_kinds;
        chain_kinds.push_back(refTo("split_node"));
        defs["lane"] = json{
            {"title", "Branch"},
            {"description", "One branch of a split: its steps run on the picture entering the split and are "
                            "blended back through the mask. The same as a merge node and its branch in a pipeline file."},
            {"type", "object"},
            {"required", json::array({"steps"})},
            {"properties",
             json{{"id", json{{"type", "string"}}},
                  {"name", json{{"type", "string"}}},
                  {"enabled", json{{"type", "boolean"}, {"default", true}}},
                  {"when", refTo("condition")},
                  {"choose", refTo("choose")},
                  {"mask", refTo("mask")},
                  {"merge", json{{"type", "object"},
                                 {"properties", json{{"blend", refTo("blend")}, {"strength", refTo("strength")}}},
                                 {"additionalProperties", false}}},
                  {"drivers", json{{"type", "object"},
                                   {"properties", json{{Drivers::kStrength, refTo("driver")}}},
                                   {"additionalProperties", false}}},
                  {"steps", refTo("chain")}}}};
        defs["split_node"] = json{
            {"title", "Split"},
            {"description", "Forks the picture into branches, which are merged back in order."},
            {"type", "object"},
            {"required", json::array({"tool", "lanes"})},
            {"properties", json{{"id", json{{"type", "string"}}},
                                {"tool", json{{"const", split_id}}},
                                {"enabled", json{{"type", "boolean"}, {"default", true}}},
                                {"params", json{{"type", "object"}}},
                                {"lanes", json{{"type", "array"}, {"items", refTo("lane")}}}}}};
        defs["chain"] = json{
            {"title", "Chain"},
            {"description", "The steps applied to a photograph, in order. In the API: `chain_json`."},
            {"type", "array"},
            {"items", json{{"oneOf", chain_kinds}}}};
        const json history_entry = json{{"type", "object"},
                                        {"required", json::array({"chain"})},
                                        {"properties", json{{"id", json{{"type", "string"}}},
                                                            {"name", json{{"type", "string"}}},
                                                            {"label", json{{"type", "string"}}},
                                                            {"at", json{{"type", "string"}, {"description", "ISO-8601, UTC."}}},
                                                            {"chain", refTo("chain")}}}};
        defs["document"] = json{
            {"title", "Edit document"},
            {"description", "A photograph's saved edit, as its sidecar file holds it. In the API: `document_json`."},
            {"type", "object"},
            {"required", json::array({"format", "version", "chain"})},
            {"properties",
             json{{"format", json{{"const", AdjustmentDocument::kFormat}}},
                  {"version", json{{"type", "integer"}, {"minimum", 1}, {"maximum", AdjustmentDocument::kVersion}}},
                  {"asset", json{{"type", "object"},
                                 {"description", "The file the edit belongs to; written by the server."}}},
                  {"updated_at", json{{"type", "string"}}},
                  {"chain", refTo("chain")},
                  {"history", json{{"type", "object"},
                                   {"description", "The undo history: `index` is the current step."},
                                   {"properties", json{{"index", json{{"type", "integer"}, {"minimum", 0}}},
                                                       {"steps", json{{"type", "array"}, {"items", history_entry}}},
                                                       {"snapshots", json{{"type", "array"}, {"items", history_entry}}}}}}}}}};

        node_kinds.push_back(refTo("merge_node"));

        defs["edge"] = json{
            {"type", "object"},
            {"required", json::array({"from", "to"})},
            {"properties", json{{"from", json{{"type", "string"}, {"description", "A node id, or \"in\" for the picture coming in."}}},
                                {"to", json{{"type", "string"}, {"description", "A node id, or \"out\"."}}},
                                {"port", json{{"enum", json::array({PipelineGraph::kLayerPort, "base"})},
                                              {"description", "\"layer\": the branch input of a merge. Left out: a node's one input, or a merge's base."}}}}},
            {"additionalProperties", false}};

        defs["pipeline"] = json{
            {"type", "object"},
            {"required", json::array({"name", "nodes", "edges"})},
            {"properties", json{{"name", json{{"type", "string"}, {"minLength", 1}}},
                                {"description", json{{"type", "string"}}},
                                {"includes_geometry", json{{"type", "boolean"}}},
                                {"created_at", json::object()},
                                {"requires",
                                 json{{"type", "array"},
                                      {"description",
                                       "What the pipeline needs of the software reading it: tool.<id>@<params version>, "
                                       "mask.<id>@<params version>, blend.<mode>, signal.<id>, field.<condition value>, "
                                       "spec.parameters, spec.parameters.conditions, spec.choose. "
                                       "Optional: a reader works out what the content uses for itself, so a list "
                                       "that is short or absent does no harm. A reader that lacks a name, listed "
                                       "or used, refuses the pipeline and says which. README.md beside this file "
                                       "has the full list."},
                                      {"items", json{{"type", "string"}, {"minLength", 1}}}}},
                                {"parameters",
                                 json{{"type", "array"},
                                      {"maxItems", Drivers::kMaxParameters},
                                      {"description",
                                       "The knobs the recipe exposes. Each must be followed by at least one driver."},
                                      {"items", refTo("parameter")}}},
                                {"nodes", json{{"type", "array"},
                                               {"items", json{{"allOf", json::array({json{{"required", json::array({"id"})}},
                                                                                     json{{"oneOf", node_kinds}}})}}}}},
                                {"edges", json{{"type", "array"}, {"minItems", 1}, {"items", refTo("edge")}}}}}};

        json schema = json::object();
        schema["$schema"] = "https://json-schema.org/draft/2020-12/schema";
        schema["$id"] = "urn:vurio:pipeline:v1";
        schema["title"] = "Vurio pipeline file";
        schema["description"] = "Generated from the tool registry by the Vurio server; do not edit. "
                                "README.md beside this file describes the format and the wiring rules a "
                                "schema cannot express, and how to check a file. $defs/chain and $defs/document are the shapes the "
                                "API (spec/api/v1) carries as JSON text.";
        schema["type"] = "object";
        schema["required"] = json::array({"format", "version", "pipelines"});
        schema["properties"] = json{{"format", json{{"const", RecipeStore::kPipelineFormat}}},
                                    {"version", json{{"const", RecipeStore::kPipelineVersion}}},
                                    {"environment", json{{"const", ConditionEngine::kEnvironmentName}}},
                                    {"minor", json{{"type", "integer"},
                                                   {"minimum", 0},
                                                   {"description", "The file was written for specification 1.<minor>. "
                                                                   "Informative: `requires` is what a reader checks."}}},
                                    {"exported_at", json{{"type", "string"}}},
                                    {"luts",
                                     json{{"type", "object"},
                                          {"description",
                                           "The tables the LUT steps name (`params.lut` of a `lut` node), by the name the "
                                           "steps use. `cube` is the table as the text of a 3D `.cube` file. A reader keeps a "
                                           "table under an id of its own and may rename the steps to it."},
                                          {"additionalProperties",
                                           json{{"type", "object"},
                                                {"required", json::array({"cube"})},
                                                {"properties", json{{"name", json{{"type", "string"}}},
                                                                    {"cube", json{{"type", "string"}}}}},
                                                {"additionalProperties", false}}}}},
                                    {"pipelines", json{{"type", "array"}, {"items", refTo("pipeline")}}}};
        schema["$defs"] = defs;
        return schema;
    }
}
