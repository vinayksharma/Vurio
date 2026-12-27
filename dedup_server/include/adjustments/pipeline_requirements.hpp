#pragma once

// SPEC-3 (docs/todo_pipeline_spec.md §8): what a pipeline needs of the
// software that reads it, so that a build which lacks something says so
// in plain words instead of failing oddly or, worse, importing a recipe
// that silently does less than its author made.
//
// A requirement is a short name:
//   tool.<id>@<n>     the tool, with parameters of version n
//   mask.<id>@<n>     the mask source, likewise
//   blend.<mode>      the blend mode
//   signal.<id>       the scene signal a driven value follows
//   field.<path>      the value a condition reads ("field.source.iso")
//   spec.parameters   the pipeline has parameters its values follow (CAP-1b)
//   spec.parameters.conditions   a condition reads a parameter (params.<id>)
//   tool.recipe@1     a step runs another recipe (recipe_calls.hpp); it
//                     is named as a tool, so a build from before it
//                     refuses it as it refuses any tool it lacks
//   spec.choose       a fork chooses one of its branches ("choose": "first")
// A build has a tool or mask source at every version up to its own.
//
// A pipeline file may list its requirements (`requires`); export writes
// the list. Import checks the list and the pipeline's own content, and
// refuses a recipe that needs something this build does not have.

#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace MediaDedup::Adjustments::PipelineRequirements
{
    // The specification is version 1.<kMinor>. A minor version only adds:
    // every file valid under an earlier minor stays valid and gives the
    // same result. Raise it when a tool, mask source, blend mode, signal,
    // condition field or file key is added after a release.
    constexpr int kMinor = 0;

    // CAP-1b: the pipeline declares parameters and has values that follow them.
    constexpr const char *kParametersFeature = "spec.parameters";
    // CAP-1b: a condition reads one of them.
    constexpr const char *kParameterConditionsFeature = "spec.parameters.conditions";
    // CAP-1b: choose-one branches.
    constexpr const char *kChooseFeature = "spec.choose";

    // Everything this build has, sorted. Tools and mask sources are listed
    // at their current version.
    std::vector<std::string> features();

    // What `chain` uses, sorted, each once.
    std::vector<std::string> of(const nlohmann::json &chain);

    // The entries of `required` this build does not have.
    std::vector<std::string> missing(const std::vector<std::string> &required);

    // One sentence for the user naming what is missing; "" when nothing is.
    std::string describe(const std::vector<std::string> &missing);

    // The check import makes: `declared` is a pipeline's `requires` (null
    // when absent), `chain` its content (null when not yet converted).
    // False with `error` when the list is malformed or something is missing.
    bool satisfied(const nlohmann::json &declared, const nlohmann::json &chain, std::string &error);

    // The values a condition reads: "source.iso", "scene.noise".
    std::vector<std::string> fieldsRead(const std::string &condition);

    // CAP-1b: the recipe parameters a condition reads as `params.<id>`,
    // each id once; and whether it names `params` at all (`'x' in params`
    // and `params['x']` read it without an id this can see).
    std::vector<std::string> parametersRead(const std::string &condition);
    bool usesParameters(const std::string &condition);
}
