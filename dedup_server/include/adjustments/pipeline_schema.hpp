#pragma once

// SPEC-1c (docs/todo_pipeline_spec.md): the JSON Schema of a pipeline file,
// generated from what this build knows — the tool registry (every tool,
// its parameters and their limits), the mask sources, the blend modes and
// the scene signals. spec/pipeline/v1/pipeline.schema.json is this output,
// committed; a unit test fails when the two differ.
//
// The schema is for writing a pipeline: an editor completes from it and a
// validator catches a misspelt tool or parameter before the file reaches
// Vurio. It is stricter than the server on one point: a parameter the tool
// does not have is an error in the schema, where the server ignores it.
// The wiring rules (pipeline_graph.hpp) and the conditions are not
// expressible in JSON Schema; the server checks those on import.

#include <nlohmann/json.hpp>

namespace MediaDedup::Adjustments::PipelineSchema
{
    nlohmann::ordered_json generate();
}
