# Vurio API specification, version 1

The published description of the Vurio server's API: all ten services.

| Service | What it is for |
|---|---|
| `SecurityService` | Pairing: one app with one server, and the session that keeps the server alive |
| `ConfigService` | The server's settings |
| `MediaLocationsService` | The folders a catalogue watches, their state, missing files |
| `DuplicatesService` | Days and their photographs, duplicate groups, ejecting and restoring, search, people |
| `AdvancedSettingsService` | Maintenance: retries, bulk ejects, the integrity check, caches, the audit trail |
| `MediaService` | Thumbnails, previews and full-size renders, and the events that say one is ready |
| `AdjustmentsService` | A photograph's edit: its chain, history, export |
| `RecipesService` | Recipes, pipeline files, colour tables |
| `PreviewService` | The live preview while editing |
| `CatalogueService` | Catalogues: create, open, rename, move, delete |

A description says what the server does today, including where that is
less than a reader would expect (a field that is never filled, a call
that reports success for an unknown id). Those places are listed in
`docs/TODO.md` under API-FIX-1.

| File | What it is |
|---|---|
| `../../../src/api/dedup.proto` | The definition: gRPC, protocol buffers version 3, package `vurio.dedup`. Clients are generated from it |
| `reference.md` | The reference page, generated from the definition's descriptions |
| `api.lock.json` | The shape clients rely on: every call's request and response, every field's number, name and type |

## One definition of the types

The API carries pipelines as JSON text, and conditions as CEL text. A
field that does so says what it follows, with a tag in its description:

- `@json urn:vurio:pipeline:v1#/$defs/chain`: the text conforms to that
  definition in `spec/pipeline/v1/pipeline.schema.json`. Three shapes
  cross the API: a **chain** (`$defs/chain`), an **edit document**
  (`$defs/document`) and a **pipeline file** (the schema itself).
- `@cel vurio.pipeline.v1`: the text is a condition in that environment
  (`spec/pipeline/v1/environment.yaml`).

The schema is generated from the server's tool definitions, so a tool's
parameters are written down once and the pipeline file, the API and the
app's controls all follow them.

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
