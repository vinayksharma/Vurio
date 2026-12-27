#pragma once
// What each tool, parameter, mask and blend mode is for, in words
// (API-FIX-1). A reader of the published schema, a person or an agent
// writing a recipe, has to be able to pick the right tool and know which
// way a value goes; a title and a range do not say that.
//
// The words live in one file, assets/tool_help.json, embedded at build
// time. They are published in spec/pipeline/v1/pipeline.schema.json as
// each definition's "description" and sent by DescribeTools. A test
// refuses a tool, a mask source or a parameter that has none, so a new
// tool cannot ship without its words.
#include <string>

namespace MediaDedup::Adjustments::ToolHelp
{
    // "" when there is none.
    const std::string &tool(const std::string &tool_id);
    // A parameter of a tool. A family key ("*_hue") answers for every
    // parameter that ends with it when the parameter has no text of its own.
    const std::string &param(const std::string &tool_id, const std::string &param_id);
    const std::string &mask(const std::string &source_id);
    const std::string &maskParam(const std::string &source_id, const std::string &param_id);
    // "invert", "feather", "op".
    const std::string &maskField(const std::string &field);
    const std::string &blendMode(const std::string &mode);
    const std::string &mergeStrength();
    const std::string &signal(const std::string &signal_id);
}
