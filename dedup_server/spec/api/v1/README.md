# Vurio API specification, version 1

The published description of the Vurio server's API: all ten services.

| File | What it is |
|---|---|
| `dedup.proto` | The definition: gRPC, protocol buffers version 3, package `vurio.dedup`. Generate a client from it in any language |
| `reference.md` | Every service, call, message and field with its description, generated from the definition |
| `api.lock.json` | The shape clients rely on: every call's request and response, every field's number, name and type |

| Service | What it is for |
|---|---|
| `SecurityService` | Pairing: one client with one server, and the session that keeps the server alive |
| `ConfigService` | The server's settings |
| `MediaLocationsService` | The folders a catalogue watches, their state, missing files |
| `DuplicatesService` | Days and their photographs, duplicate groups, ejecting and restoring, search, people |
| `AdvancedSettingsService` | Maintenance: retries, bulk ejects, the integrity check, caches, the audit trail |
| `MediaService` | Thumbnails, previews and full-size renders, and the events that say one is ready |
| `AdjustmentsService` | A photograph's edit: its chain, history, lens profile, export |
| `RecipesService` | Recipes, pipeline files, conditions, colour tables |
| `PreviewService` | The live preview while editing |
| `CatalogueService` | Catalogues: create, open, rename, move, delete |

A description says what the server does today, including where that is
less than a reader would expect (a field that is never filled). Such
places are said in the description of the call or field itself.

## Connecting

The server is the private back end of one running Vurio app. It is not a
network service.

- **Where.** Each server instance has a folder
  `~/.vurio/instances/<server pid>/` holding `grpc.sock`, a Unix domain
  socket that speaks plaintext gRPC, and `grpc.cookie`, a file only the
  user can read.
- **Pairing.** `SecurityService.Handshake` with the cookie's text and the
  client's `client_version` and `client_commit`. The reply's
  `session_token` goes in the metadata header `x-vurio-token` of every
  other call. A refusal is in the reply (`ok` false, `error_message`).
- **The build check.** Version and commit must equal the server's. The
  app and its server are built as a pair and the check keeps a stale one
  from talking to a new one.
- **The session.** After pairing, open `SecurityService.Session` and keep
  the stream open: it is the client's hold on the server. One client
  holds it at a time; a second `Handshake` is answered `BUSY`. When the
  stream ends the server shuts down.

So today the server has one client, and while the app is running that
client is the app. **There is not yet a supported way for a second
client, such as an AI agent, to work beside the running app.** What an
agent can do today:

- **Write a pipeline file** (`../../pipeline/v1/README.md`) and hand it
  to the user, who imports it in the app. Writing a recipe needs no
  connection at all.
- **Drive a server of its own** on a catalogue set aside for it, as the
  only client, with a client built from the same commit as that server.

## Did the call work?

Check two things, in this order.

1. **The gRPC status.** Anything but `OK` means the call was refused or
   failed: `UNAUTHENTICATED` (no token), `INVALID_ARGUMENT` (the request,
   with the reason as the message), `NOT_FOUND` (the photograph is not in
   the library, the recipe does not exist), `FAILED_PRECONDITION` (no
   catalogue is open), `UNAVAILABLE` (not ready yet; the description says
   which event to wait for). A reply's fields are not delivered with a
   status that is not `OK`.
2. **The reply's own flag,** where it has one: `success`, `ok` or `found`,
   with `error_message` or `message` beside it. Many calls that work file
   by file, or that check something, answer `OK` and report the outcome
   here, with counts. `success` true with a `failure_count` above 0 means
   some files were left; `error_message` then gives the last reason.

Each call's description in `reference.md` says which statuses it uses and
what its flag means.

## Editing a photograph: the calls in order

A photograph is named by `file_path`, its absolute path in the library.

| Step | Call | Note |
|---|---|---|
| What can I use? | `AdjustmentsService.DescribeTools` | Every tool, mask source and blend mode with its parameters, ranges, defaults and descriptions; `document_version` for the envelope below |
| What is there now? | `AdjustmentsService.GetAdjustments` | The saved edit and its history; `has_adjustments` false for an untouched photograph |
| Is my chain valid? | `RecipesService.ValidateChain` | Checks a chain without saving; with `file_path`, against that photograph |
| Save | `AdjustmentsService.SetAdjustments` | The whole edit document. Sends the event `adjustments` |
| Undo, redo | `AdjustmentsService.StepHistory` | `delta` -1 or 1 |
| Lens correction | `AdjustmentsService.LensProfile` | Returns the `lens` step's parameters for this photograph's camera and lens, to put in the chain |
| Look at it | `PreviewService.RenderPreview` | The edited picture as JPEG bytes. `MediaService.GetPreview` at screen size is the picture **without** its edits |
| Export | `AdjustmentsService.ExportRendered` | Writes a file with the saved edit applied |

**The edit document** sent to `SetAdjustments`:

```json
{"format": "vurio-adjustments", "version": 2,
 "chain": [
   {"tool": "exposure", "params": {"version": 1, "ev": 0.33}},
   {"tool": "sharpen", "params": {"version": 1, "amount": 0.4}}
 ]}
```

`version` is `DescribeTools.document_version`. Send the whole chain as it
should be afterwards: to add a step, read the document, add to its
chain, send it back. The server gives each step an id, keeps the
history and adds a step to it, labelled with `step_label`. The saved
edit is the last one written: there is no check that the edit you read
is still the current one, so do not edit a photograph the user is
editing in the app.

**Straighten and crop.** After a straighten the canvas is the box around
the turned picture, with empty corners, and the crop that must follow is
given in fractions of that box. For a picture W by H turned by t degrees
(either way; use the angle's size), and a crop of aspect a = width /
height:

```
box_w = W cos t + H sin t        box_h = W sin t + H cos t
h = min( W / (a cos t + sin t),  H / (a sin t + cos t) )      w = a h
width = w / box_w    height = h / box_h    left = (1 - width) / 2    top = (1 - height) / 2
```

Take w and h about half a percent smaller than this: the box is a pixel
or two larger than the formula and the corners must lie on the picture.
`ValidateChain` with `file_path` says whether they do. For a 6000 by 4000
picture turned 2 degrees counter-clockwise and cropped 4:5 upright:

```json
[{"tool": "rotate", "params": {"version": 1, "quarter_turns": 0, "angle": -2}},
 {"tool": "crop", "params": {"version": 1, "left": 0.2464, "top": 0.0377, "width": 0.5072, "height": 0.9247,
                             "aspect": "custom", "custom_aspect": 0.8}}]
```

A **chain** is the edit as an ordered list of steps, which is what the
server stores and renders. A **pipeline file** is the same thing in the
exchange format, a graph of nodes and edges. Where a chain has a branch
it is a step `{"tool": "split", "lanes": [...]}`; the schema's
`$defs/chain` has the shape. Geometry steps come first in a chain's
effect whatever their position: a `lens` step, then `rotate`, then
`crop`. A straighten must be followed by a crop inside the turned
picture.

## Recipes: the calls in order

| Step | Call | Note |
|---|---|---|
| Check a pipeline file | `RecipesService.ImportRecipes` with `check_only` | Stores nothing; `valid` or the reason for each recipe |
| Check a condition | `RecipesService.CheckCondition` | Parses it; with `file_path`, evaluates it and lists every value it read |
| What does this photograph measure as? | `RecipesService.GetSceneSignals` | The signals a driver can follow |
| Store | `RecipesService.ImportRecipes` | Each outcome carries the stored recipe's `recipe_id` |
| Apply | `RecipesService.ApplyRecipe` | `parameters` sets the knobs by id; one left out takes its default, an unknown name is refused |
| Move a knob afterwards | `RecipesService.SetChainParameters` | Returns the chain with the new values; save it with `SetAdjustments` |
| Take it back | `AdjustmentsService.StepHistory` | `delta` -1 |

## One definition of the types

The API carries pipelines as JSON text, and conditions as CEL text. A
field that does so says what it follows, with a tag in its description:

- `@json urn:vurio:pipeline:v1#/$defs/chain`: the text conforms to that
  definition in `../../pipeline/v1/pipeline.schema.json`. Three shapes
  cross the API: a **chain** (`$defs/chain`), an **edit document**
  (`$defs/document`) and a **pipeline file** (the schema itself).
- `@cel vurio.pipeline.v1`: the text is a condition in that environment
  (`../../pipeline/v1/environment.yaml`).

The schema is generated from the server's tool definitions, so a tool's
parameters are written down once and the pipeline file, the API and the
app's controls all follow them.

## Compatibility

Within version 1 things are only added: no call, message or field is
removed, renumbered, renamed or retyped, and no enum value is removed.
A breaking change is a new version of this specification.
