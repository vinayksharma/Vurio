# Keeping the API specification true

For whoever changes the server. The published specification is
`spec/api/v1`; readers of it are not sent here.

## What keeps it true

The unit tests in `tests/unit/test_api_spec.cpp` (`ApiSpecTest`) fail when:

- a service, call, message, field, enum or enum value has no description;
- a field that carries JSON does not say which schema, or names one that
  does not exist (`@json none`: JSON with no published schema; `@text`: a
  field named `*_json` that holds plain text);
- `reference.md` or `api.lock.json` differs from what the definition
  generates;
- a change would break a client: a call, message or field removed, a
  field's number, name or type changed, or an enum value removed or
  renamed. Adding is always allowed;
- the starter recipes, the published example, or the chain and document
  the server makes from them do not validate against the schema.

## Changing the API

1. Edit `src/api/dedup.proto`. Describe everything you add. Add fields
   and calls; do not renumber, rename or retype what is published.
2. Run the tests once with `VURIO_UPDATE_SPEC=1` to rewrite `reference.md`
   and `api.lock.json`, and commit them with the change.
3. A change that breaks clients is refused unless `VURIO_ALLOW_BREAKING=1`
   is set as well. That is a new version of this specification (`v2`),
   not an edit of this one.

## The definition's published copy

`spec/api/v1/dedup.proto` is a copy of `src/api/dedup.proto`, rewritten by
the same `VURIO_UPDATE_SPEC=1` run. `ApiSpecTest` fails when the two
differ, and when any file under `spec/` names a path outside `spec/`:
the folder is handed to people and agents who have nothing else.

## Tool descriptions

`assets/tool_help.json` holds what each tool, parameter, mask source,
blend mode and signal is for. The schema and `DescribeTools` publish it.
`ToolHelpTest` fails when anything published has no text, so a new tool
or parameter needs its words before it can ship. Write the direction of
every value (which way positive goes) and its unit, and check the
direction on a picture, not from the formula.
