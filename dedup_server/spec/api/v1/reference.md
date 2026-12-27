# Vurio API, version 1: the pipeline services

Generated from `src/api/dedup.proto` by the unit test `ApiSpecTest`; do not edit.
Change the descriptions in the definition and run the test with `VURIO_UPDATE_SPEC=1`.

The API is gRPC. The definition is protocol buffers version 3, package `vurio.dedup`; a client in any
language is generated from it. This page covers the services that carry pipelines.

Text fields that carry structured content say what they follow:

- **JSON** fields conform to a definition in the pipeline schema,
  [pipeline.schema.json](../../pipeline/v1/pipeline.schema.json) (`urn:vurio:pipeline:v1`).
- **CEL** fields are conditions in the environment [vurio.pipeline.v1](../../pipeline/v1/environment.yaml).

So a pipeline file, a chain sent to the API and a condition typed into the app are checked against
one definition of their types.

## Services

### AdjustmentsService

Non-destructive edits to one photograph.

An edit is a document: a chain of tools with their settings, and the
photograph's undo history. It crosses the API as JSON text, the same
text its sidecar file holds, so adding a tool never changes this file.
The limits and defaults of every tool come from DescribeTools: a client
builds its controls from them and hard-codes no range.

A photograph is named by `file_path`, its absolute path in the library.

| Call | Takes | Returns | What it does |
|---|---|---|---|
| `DescribeTools` | [Empty](#empty) | [ToolDescriptors](#tooldescriptors) | The tools, mask sources and blend modes this server offers. |
| `GetAdjustments` | [AdjustmentsFileRequest](#adjustmentsfilerequest) | [AdjustmentDocumentResponse](#adjustmentdocumentresponse) | The photograph's saved edit and its history. |
| `SetAdjustments` | [SetAdjustmentsRequest](#setadjustmentsrequest) | [SetAdjustmentsResponse](#setadjustmentsresponse) | Checks and saves an edit, writes its sidecar file (or queues it while the folder is unreachable), discards the photograph's cached renders and sends a MediaReadyEvent "adjustments". INVALID_ARGUMENT carries the refusing tool's message; NOT_FOUND: the file is not in the library. |
| `GetEditsRoot` | [EditsRootRequest](#editsrootrequest) | [EditsRootResponse](#editsrootresponse) | The folder a media location's sidecar files are kept in. By default it is the location itself. |
| `SetEditsRoot` | [SetEditsRootRequest](#seteditsrootrequest) | [SetEditsRootResponse](#seteditsrootresponse) | Changes that folder and moves the existing sidecars into it. Refused when another location uses the folder, or when one lies inside the other. |
| `StepHistory` | [StepHistoryRequest](#stephistoryrequest) | [AdjustmentDocumentResponse](#adjustmentdocumentresponse) | Moves through the photograph's undo history. The chain of the step moved to is saved like any edit, without adding a step, and the resulting document is returned. OUT_OF_RANGE: there is no such step. |
| `SnapshotHistory` | [SnapshotRequest](#snapshotrequest) | [AdjustmentDocumentResponse](#adjustmentdocumentresponse) | Saves, restores, renames or deletes a named snapshot of the chain, kept beside the undo history. |
| `MaskStatus` | [Empty](#empty) | [MaskStatusResponse](#maskstatusresponse) | The state of the detected-mask sources: backends, models and cache. |
| `ClearMaskCache` | [Empty](#empty) | [MaskStatusResponse](#maskstatusresponse) | Deletes the cached detected masks and returns the state afterwards. |
| `ExportRendered` | [ExportRequest](#exportrequest) | [ExportResponse](#exportresponse) | Renders the saved chain at full resolution and writes a NEW file into `folder`. The source is never touched and an existing name is never reused (" (2)", " (3)" are appended). The new file gets no sidecar and is not added to the library by this call. INVALID_ARGUMENT: format, quality or folder; NOT_FOUND: the file is not in the library or is missing; PERMISSION_DENIED: the folder is not writable; INTERNAL: decoding or encoding failed. A MediaReadyEvent "export" follows every attempt. |
| `GetExportSettings` | [ExportSettingsRequest](#exportsettingsrequest) | [ExportSettingsResponse](#exportsettingsresponse) | EXPORT-1: what an export does, as the user last set it. Kept in the catalogue's database, so it belongs to the catalogue and not to the computer's app preferences. `stored` is false until the first SetExportSettings; the settings are then the defaults. |
| `SetExportSettings` | [SetExportSettingsRequest](#setexportsettingsrequest) | [ExportSettingsResponse](#exportsettingsresponse) | Replaces the stored settings with these. INVALID_ARGUMENT: quality outside 0..100, a negative size or resolution, or denoise outside [0, 1]. |

### RecipesService

Recipes: named chains that can be applied to any photograph.

A recipe is checked when it is saved, imported and applied. Recipes are
exchanged as pipeline files (spec/pipeline/v1). The client reads and
writes those files: the server takes and returns their text and stays
out of the user's folders.

| Call | Takes | Returns | What it does |
|---|---|---|---|
| `ListRecipes` | [Empty](#empty) | [RecipeList](#recipelist) | Every stored recipe, by name, archived ones included. |
| `SaveRecipe` | [SaveRecipeRequest](#savereciperequest) | [RecipeResponse](#reciperesponse) | Saves a chain as a new recipe. INVALID_ARGUMENT: the chain was refused (the message names the step); ALREADY_EXISTS: the name is taken; NOT_FOUND: `from_file_path` has no edit. |
| `UpdateRecipe` | [UpdateRecipeRequest](#updatereciperequest) | [RecipeResponse](#reciperesponse) | Renames a recipe, changes its description or replaces its chain. |
| `DeleteRecipe` | [RecipeIdRequest](#recipeidrequest) | [Empty](#empty) | Deletes a recipe. A deleted starter recipe is not offered again. |
| `SetRecipeArchived` | [SetRecipeArchivedRequest](#setrecipearchivedrequest) | [RecipeResponse](#reciperesponse) | Archives or restores a recipe. An archived recipe stays stored and keeps its name, but clients leave it out of the list they offer. |
| `ValidateChain` | [ValidateChainRequest](#validatechainrequest) | [ValidateChainResponse](#validatechainresponse) | Checks a chain without saving anything; against a photograph when `file_path` is set. |
| `ApplyRecipe` | [ApplyRecipeRequest](#applyreciperequest) | [SetAdjustmentsResponse](#setadjustmentsresponse) | Applies a recipe to a photograph and saves the result as one history step. Conditions are answered and driven values written for that photograph first. |
| `AutoEnhance` | [AdjustmentsFileRequest](#adjustmentsfilerequest) | [SetAdjustmentsResponse](#setadjustmentsresponse) | Measures the photograph and saves the tools that correct it, as one group named "Auto". A new group goes at the end of the chain and corrects the photograph as it looks now. One that is already there is replaced in place and corrects the photograph as it reaches that place; steps after it are kept. A tool is left out when the photograph does not need it, and when a step before the group already sets what it would correct (colour, tone, saturation, noise or sharpness). A RAW file is developed first. INVALID_ARGUMENT: nothing to add; the message says whether the photograph needs nothing or the chain already sets it all. NOT_FOUND: the photograph could not be read. |
| `CheckCondition` | [CheckConditionRequest](#checkconditionrequest) | [CheckConditionResponse](#checkconditionresponse) | Checks a condition and, when a file is given, answers it for that photograph. Also lists what a condition can read, with the photograph's values. An empty expression is not checked: the reply carries the list alone. |
| `ExportRecipes` | [RecipeIdsRequest](#recipeidsrequest) | [RecipesFile](#recipesfile) | The text of a pipeline file holding the named recipes. |
| `ImportRecipes` | [ImportRecipesRequest](#importrecipesrequest) | [ImportRecipesResult](#importrecipesresult) | Stores the recipes in a pipeline file's text and reports what became of each. |
| `ListLuts` | [Empty](#empty) | [LutList](#lutlist) | The 3D colour tables a LUT step can name (`params.lut` of the `lut` tool), by name. They are kept with the recipes and belong to the app, not to one catalogue. |
| `AddLut` | [AddLutRequest](#addlutrequest) | [LutResponse](#lutresponse) | Reads the text of a 3D `.cube` file and keeps the table. A table with the same numbers as one already kept is not stored twice: the reply is the one that is there, under the name it has. |
| `RemoveLut` | [LutIdRequest](#lutidrequest) | [LutResponse](#lutresponse) | Forgets a table. A step that names it then changes nothing. |
| `GetSceneSignals` | [SceneSignalsRequest](#scenesignalsrequest) | [SceneSignalsResponse](#scenesignalsresponse) | The scene signals a value may follow, with the photograph's readings. An empty `file_path` returns the list without readings. |
| `ResolveDrivers` | [ResolveDriversRequest](#resolvedriversrequest) | [ResolveDriversResponse](#resolvedriversresponse) | Makes a chain that comes from another photograph this photograph's: every value that follows a signal is written for it, and every step and branch with a condition is switched on or off by the condition's answer. Nothing is saved. |
| `SetChainParameters` | [SetChainParametersRequest](#setchainparametersrequest) | [SetChainParametersResponse](#setchainparametersresponse) | CAP-1b: moves the knobs of one applied recipe. The values are written into the drivers that follow those parameters and the values the drivers give are written into their steps; a step or branch of that recipe whose condition reads a parameter is switched on or off by the condition's new answer; nothing else in the chain changes and nothing is saved. The answer also lists the recipe's parameters as they now stand; with no `values` it only lists them. |

### PreviewService

The live preview of an edit in progress.

Every frame is rendered by the server from the photograph's decoded
working-size picture, through the document the client is editing,
saved or not. A client keeps one request in flight and sends its newest
document when the previous frame returns.

| Call | Takes | Returns | What it does |
|---|---|---|---|
| `RenderPreview` | [RenderPreviewRequest](#renderpreviewrequest) | [PreviewFrame](#previewframe) | Renders one frame. INVALID_ARGUMENT: the document was refused; NOT_FOUND: the file is not in the library. |
| `ReleasePreview` | [AdjustmentsFileRequest](#adjustmentsfilerequest) | [Empty](#empty) | Drops the photograph's render session (the decoded picture and the cached steps) now. Sessions also expire on their own. |
| `PickParams` | [PickParamsRequest](#pickparamsrequest) | [PickParamsResponse](#pickparamsresponse) | The eyedropper: the values a step should take for a point picked on the picture. The server reads the colour ENTERING that step at the point, and the step's tool works out the values. INVALID_ARGUMENT carries the reason (no such step, the tool has no eyedropper, the spot is too dark, clipped or outside the picture); NOT_FOUND: the file is not in the library. |

## Messages

### Empty

Nothing: a call that takes or returns no data.

### ExportSettings

The user's export settings (EXPORT-1). The app applies them when it
builds an ExportRequest; the server stores them and does not enforce
them.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `folder` | `string` | The export folder. Empty: the app's default, the user's Pictures folder. |
| 2 | `format` | `string` | "jpeg" \| "png" \| "tiff" \| "heic" \| "webp" \| "avif". Empty: the server's default. |
| 3 | `quality` | `int32` | 1..100; 0 = the server's default. |
| 4 | `limit_long_side` | `bool` | Whether the long side is limited. |
| 5 | `max_side` | `int32` | The long-side limit in pixels, used while limit_long_side is on. |
| 6 | `denoise` | `double` | AI finishing: the denoise strength 0..1 (0 = off). |
| 7 | `upscale` | `bool` | AI finishing: the ×2 upscale. |
| 8 | `dpi` | `int32` | The resolution tag in pixels per inch; 0 = leave the source's. |
| 9 | `original` | `bool` | Export the source file itself in place of the rendered picture. Counts only while allow_source_files is on. |
| 10 | `allow_quality_and_dpi` | `bool` | Export control: quality and resolution may be chosen. On by default. |
| 11 | `allow_source_files` | `bool` | Export control: source files may be exported. Off by default. |
| 12 | `overwrite` | `bool` | Replace a file of the same name in the export folder instead of adding " (2)". Off by default. |
| 13 | `scope` | `string` | Which photos of a duplicate group a day's or a search's export takes. A photo in no group is always exported, and a photo the user picked by hand (the viewer) is exported whatever this says. "distinct" (the default, also ""): the group's representative and the members that are not duplicates of it at the current duplicate threshold (their distance from the representative is above it). "representatives": only the group's representative. "all": every member of the group. |

### ExportSettingsRequest

Asks for the stored export settings.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `default_folder` | `string` | The folder the app uses when `folder` is empty, so the answer can say whether that folder is watched. |

### SetExportSettingsRequest

The export settings to store.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `settings` | [ExportSettings](#exportsettings) | All of them: what is stored is replaced, not merged. |
| 2 | `default_folder` | `string` | As in ExportSettingsRequest. |

### ExportSettingsResponse

The export settings as stored, and what is known of the export folder.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `settings` | [ExportSettings](#exportsettings) | The stored settings, or the defaults. |
| 2 | `stored` | `bool` | False: nothing was ever stored and `settings` holds the defaults. |
| 3 | `watched_location` | `string` | The media location the export folder is, or is inside; empty when it is in none. An export is only a file: it is never added to the catalogue by exporting. Inside a location it is found by that location's next scan, like any other new file there. |

### ExportRequest

What to export and how.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `file_path` | `string` | The photograph to render. |
| 2 | `folder` | `string` | The destination directory. |
| 3 | `format` | `string` | One of ToolDescriptors.export_formats ("jpeg", "png", "tiff", and where the server can write them "heic", "webp", "avif"); "" = the server's default (ToolDescriptors.export_default_format). |
| 4 | `quality` | `int32` | Quality for JPEG, HEIC, WebP and AVIF, 1 to 100; 0 = the server's default. |
| 5 | `max_side` | `int32` | Limit on the longer side, in pixels; 0 = the full size. |
| 6 | `name_suffix` | `string` | The file is named <stem>-<suffix>.<ext>; "" = the applied recipe's name, or "edit", or for a photograph with no edits no suffix at all: <stem>.<ext>. |
| 7 | `denoise` | `double` | AI denoise run once over the rendered picture: 0 = off, otherwise the strength, up to 1. Needs ToolDescriptors.export_denoise_available. |
| 8 | `upscale` | `int32` | AI upscale after the size limit: 1 = off, 2 = twice the size. Needs ToolDescriptors.export_upscale_available. |
| 9 | `dpi` | `int32` | The resolution written into the file, in pixels per inch. It is a tag: the picture is not resampled. 0 = what the source's own data says. |
| 10 | `original` | `bool` | Copy the source file itself, untouched and under its own name, instead of rendering: format, quality, max_side, name_suffix, dpi, denoise and upscale do not apply, and the response's width and height are 0. |
| 11 | `overwrite` | `bool` | Replace a file of the same name in the folder instead of adding " (2)". The old file stays until the new one is whole. Never replaced, whatever this says: the source itself, a photograph of the catalogue, and anything that is not a regular file; the export then gets a fresh name. |

### ExportResponse

The file an export wrote.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `written_path` | `string` | Its absolute path. |
| 2 | `width` | `int32` | Its width in pixels. |
| 3 | `height` | `int32` | Its height in pixels. |
| 4 | `exif_copied` | `bool` | The source's EXIF data was copied into it. |
| 5 | `warning` | `string` | Why EXIF was not copied, or not completely; "" otherwise. |
| 6 | `replaced` | `bool` | An existing file of that name was replaced (ExportRequest.overwrite). |

### RecipeParameter

A knob a recipe exposes: its steps' values follow it (CAP-1b).

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | The name the recipe's drivers use: lower-case letters, digits, "_". |
| 2 | `label` | `string` | The name shown to the user. |
| 3 | `min` | `double` | The lowest value. |
| 4 | `max` | `double` | The highest value. |
| 5 | `default_value` | `double` | The value the recipe is applied with unless another is given. |
| 6 | `value` | `double` | Where the knob stands on this chain. |
| 7 | `description` | `string` | What the knob does, in a sentence; may be empty. |

### SetChainParametersRequest

The knobs to move on a chain.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `chain_json` | `string` | The chain. JSON: [chain](../../pipeline/v1/pipeline.schema.json) (`$defs/chain`) or [document](../../pipeline/v1/pipeline.schema.json) (`$defs/document`). |
| 2 | `group_id` | `string` | Which applied recipe: the `group.id` its top-level steps share. Empty: the steps that belong to no applied recipe. |
| 3 | `values` | `map<string, double>` | The new values by parameter id, each held within its limits. A name that is not a parameter of that recipe refuses the request. |
| 4 | `whole_chain` | `bool` | True: `group_id` is ignored and the whole chain is one recipe (a recipe's own chain, before it is applied). |
| 5 | `file_path` | `string` | The photograph the chain is on. A condition of that recipe that reads a parameter (`params.<id>`) is answered again and its step switched on or off; with "" only the conditions that read nothing of the photograph are. |

### SetChainParametersResponse

The chain with the knobs moved.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `ok` | `bool` | False: the request was refused; `error_message` says why. |
| 2 | `error_message` | `string` | Why the request was refused; "" otherwise. |
| 3 | `chain_json` | `string` | The chain, as a node array. JSON: [chain](../../pipeline/v1/pipeline.schema.json) (`$defs/chain`). |
| 4 | `resolved` | `int32` | How many values were written from the parameters. |
| 5 | `parameters` | list of [RecipeParameter](#recipeparameter) | The recipe's parameters as they now stand. |
| 6 | `conditions_changed` | `int32` | How many steps and branches a condition switched on or off. |
| 7 | `condition_errors` | list of `string` | Conditions that had no answer; their steps are as they were. |

### SceneSignal

A measure of the scene or a camera value that a tool's value can follow.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | Its name in a chain: "scene_brightness". |
| 2 | `label` | `string` | Its name for people: "Scene brightness". |
| 3 | `low_label` | `string` | What the low end means: "Dark". |
| 4 | `high_label` | `string` | What the high end means: "Bright". |
| 5 | `min` | `double` | The lowest value it takes. |
| 6 | `max` | `double` | The highest value it takes. |
| 7 | `advanced` | `bool` | A raw camera value (ISO, shutter, aperture), listed apart from the scene measures. |
| 8 | `available` | `bool` | The photograph has it. False without a file, and for a camera value the file does not record. |
| 9 | `value` | `double` | The photograph's reading; meaningful when `available`. |

### SceneSignalsRequest

Which photograph to read the signals for.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `file_path` | `string` | The photograph; "" = list the signals without readings. |

### SceneSignalsResponse

The scene signals.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `signals` | list of [SceneSignal](#scenesignal) | Every signal this server offers, the scene measures first. |

### ResolveDriversRequest

A chain and the photograph it is to be made ready for.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `file_path` | `string` | The photograph. |
| 2 | `chain_json` | `string` | The chain. JSON: [chain](../../pipeline/v1/pipeline.schema.json) (`$defs/chain`) or [document](../../pipeline/v1/pipeline.schema.json) (`$defs/document`). |

### ResolveDriversResponse

The chain made ready for the photograph.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `ok` | `bool` | False: the chain was refused; `error_message` says why. |
| 2 | `error_message` | `string` | Why the chain was refused; "" otherwise. |
| 3 | `chain_json` | `string` | The chain, as a node array. JSON: [chain](../../pipeline/v1/pipeline.schema.json) (`$defs/chain`). |
| 4 | `resolved` | `int32` | How many values were written from signals. |
| 5 | `conditions_changed` | `int32` | How many steps and branches their condition switched on or off. |
| 6 | `condition_errors` | list of `string` | One message for each condition that has no answer for the photograph. Those steps are returned as they came. |

### Recipe

A stored recipe.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | Its identifier; stable for the life of the recipe. |
| 2 | `name` | `string` | Its name, unique among recipes. |
| 3 | `description` | `string` | What it does, in a sentence. |
| 4 | `chain_json` | `string` | Its chain, as a node array. JSON: [chain](../../pipeline/v1/pipeline.schema.json) (`$defs/chain`). |
| 5 | `node_count` | `int32` | How many top-level steps the chain has. |
| 6 | `includes_geometry` | `bool` | The chain crops, rotates or corrects perspective. |
| 7 | `source` | `string` | Where it came from: "user", "imported" or "builtin" (a starter). |
| 8 | `created_at` | `int64` | When it was created, in seconds since 1970 UTC. |
| 9 | `updated_at` | `int64` | When it last changed, in seconds since 1970 UTC. |
| 10 | `archived` | `bool` | Kept, but left out of the list clients offer. |

### RecipeList

The stored recipes.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `recipes` | list of [Recipe](#recipe) | By name, archived ones included. |

### SetRecipeArchivedRequest

Archive or restore one recipe.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | The recipe. |
| 2 | `archived` | `bool` | True to archive, false to restore. |

### SaveRecipeRequest

A new recipe.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `name` | `string` | Its name. |
| 2 | `description` | `string` | What it does; may be empty. |
| 3 | `chain_json` | `string` | The chain to save, as a node array or a whole document. Ignored when `from_file_path` is set. JSON: [chain](../../pipeline/v1/pipeline.schema.json) (`$defs/chain`) or [document](../../pipeline/v1/pipeline.schema.json) (`$defs/document`). |
| 4 | `from_file_path` | `string` | Save this photograph's saved chain instead of `chain_json`. |
| 5 | `include_geometry` | `bool` | Keep crop, rotation and perspective steps. They are left out by default, because they rarely suit another photograph. |

### RecipeResponse

The recipe after a change, or why the change was refused.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `success` | `bool` | False: nothing was changed; `error_message` says why. |
| 2 | `error_message` | `string` | Why the change was refused; "" otherwise. |
| 3 | `recipe` | [Recipe](#recipe) | The recipe as it is now stored. |

### UpdateRecipeRequest

Changes to one recipe.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | The recipe. |
| 2 | `name` | `string` | Its new name; "" = keep the name. |
| 3 | `description` | `string` | Its new description. |
| 4 | `set_chain` | `bool` | True: replace the chain with `chain_json`. |
| 5 | `chain_json` | `string` | The new chain; read only when `set_chain`. JSON: [chain](../../pipeline/v1/pipeline.schema.json) (`$defs/chain`) or [document](../../pipeline/v1/pipeline.schema.json) (`$defs/document`). |

### RecipeIdRequest

One recipe, by identifier.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | The recipe. |

### ValidateChainRequest

A chain to check.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `chain_json` | `string` | The chain. JSON: [chain](../../pipeline/v1/pipeline.schema.json) (`$defs/chain`) or [document](../../pipeline/v1/pipeline.schema.json) (`$defs/document`). |
| 2 | `file_path` | `string` | Check it against this photograph (its size, its crop); "" = check the chain on its own. |

### ValidateChainResponse

Whether the chain is sound.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `ok` | `bool` | True: the chain can be saved and rendered. |
| 2 | `error_message` | `string` | Why it was refused, naming the step; "" otherwise. |
| 3 | `node_count` | `int32` | How many top-level steps it has. |

### CheckConditionRequest

A condition to check.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `expression` | `string` | The condition; "" = only list what a condition can read. CEL: [vurio.pipeline.v1](../../pipeline/v1/environment.yaml). |
| 2 | `file_path` | `string` | Answer it for this photograph; "" = check it without answering. |
| 3 | `parameters` | `map<string, double>` | The parameters of the recipe the condition belongs to, by id, each at the value its knob stands at: what `params.<id>` reads. A condition that reads one not listed here is refused. |

### ConditionField

One value a condition can read.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `path` | `string` | How a condition names it: "source.iso". |
| 2 | `kind` | `string` | "number", "text", "bool" or "time". A time is read through CEL's timestamp functions: source.capture_time.getHours(). |
| 3 | `optional` | `bool` | A photograph may be without it; a condition can test for it with has(). |
| 4 | `has_value` | `bool` | The photograph has it. Always false without a file. |
| 5 | `value_text` | `string` | The photograph's value, written out for display. |

### CheckConditionResponse

What the check found.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `ok` | `bool` | True: the expression is a valid condition. False for an empty one. |
| 2 | `error_message` | `string` | The checker's message, or why the condition could not be answered; "" otherwise. |
| 3 | `answered` | `bool` | True: `answer` holds the photograph's answer. |
| 4 | `answer` | `bool` | The condition's answer for the photograph. |
| 5 | `fields` | list of [ConditionField](#conditionfield) | Everything a condition can read, in declaration order. |

### ApplyRecipeRequest

A recipe to apply and where.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `file_path` | `string` | The photograph. |
| 2 | `recipe_id` | `string` | The recipe. |
| 3 | `mode` | `string` | "replace" the photograph's chain, "append" to it, or "insert" into it at `index`. |
| 4 | `index` | `int32` | Where to insert, counted in top-level steps from 0. |
| 5 | `parameters` | `map<string, double>` | CAP-1b: values for the recipe's parameters, by id; one left out takes its default. A name the recipe does not have refuses the request. |

### RecipeIdsRequest

Several recipes, by identifier.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `ids` | list of `string` | The recipes; empty = all of them. |

### RecipesFile

The text of a pipeline file.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `json` | `string` | The file's text. JSON: [pipeline file](../../pipeline/v1/pipeline.schema.json). |

### LutRecord

One 3D colour table of the LUT library.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | What a LUT step calls it by: 64 hexadecimal characters, the SHA-256 of the table's size, domain and entries. |
| 2 | `name` | `string` | Its name: the one given when it was added, else the file's TITLE. |
| 3 | `size` | `int32` | N: the table has N × N × N entries. |
| 4 | `created_at` | `int64` | When it was added, in seconds since 1970 (UTC). |

### LutList

The LUT library.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `luts` | list of [LutRecord](#lutrecord) | The tables, by name. |

### AddLutRequest

A table to add.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `name` | `string` | What to call it; "" = the file's TITLE, or "LUT" and the start of its id when the file has none. |
| 2 | `cube_text` | `string` | The text of a 3D `.cube` file (LUT_3D_SIZE 2 to 65). |

### LutIdRequest

One table, by identifier.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | The table. |

### LutResponse

What became of a table.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `success` | `bool` | False: nothing was done; `error_message` says why. |
| 2 | `error_message` | `string` | Why not ("line 12: an entry is not three numbers"); "" otherwise. |
| 3 | `lut` | [LutRecord](#lutrecord) | The table as it is kept. Unset when `success` is false. |

### ImportRecipesRequest

A pipeline file to import.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `json` | `string` | The file's text. A file in the older "vurio-recipes" format is accepted too. JSON: [pipeline file](../../pipeline/v1/pipeline.schema.json). |
| 2 | `conflict_policy` | `string` | What to do when a name is already taken: "keep_both" (the new one is renamed), "replace" or "skip". |

### ImportOutcome

What became of one recipe in an imported file.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `name` | `string` | The recipe's name in the file. |
| 2 | `outcome` | `string` | "imported", "renamed", "replaced", "skipped" or "error". |
| 3 | `message` | `string` | The new name when renamed, the reason when refused; "" otherwise. |

### ImportRecipesResult

What an import did.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `success` | `bool` | False: the text is not a pipeline file; `error_message` says why. |
| 2 | `error_message` | `string` | Why the file was refused as a whole; "" otherwise. |
| 3 | `imported` | `int32` | How many recipes were stored as new. |
| 4 | `replaced` | `int32` | How many replaced a stored recipe. |
| 5 | `skipped` | `int32` | How many were skipped. |
| 6 | `outcomes` | list of [ImportOutcome](#importoutcome) | One entry for each recipe in the file, in the file's order. |

### PickParamsRequest

A point picked on the picture, for one step.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `file_path` | `string` | The photograph. |
| 2 | `document_json` | `string` | The document being edited. JSON: [document](../../pipeline/v1/pipeline.schema.json) (`$defs/document`). |
| 3 | `node_id` | `string` | The step the values are for. |
| 4 | `x` | `double` | The point's horizontal position in the unedited picture, 0 at the left edge and 1 at the right. |
| 5 | `y` | `double` | The point's vertical position in the unedited picture, 0 at the top and 1 at the bottom. |

### PickParamsResponse

What the eyedropper found.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `values` | `map<string, double>` | Parameter name to value, each within the parameter's limits. When ToolDescriptor.pick_drag is set these are weights instead. |
| 2 | `note` | `string` | A remark to show the user; "" = none. |

### RenderPreviewRequest

One frame to render.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `file_path` | `string` | The photograph. |
| 2 | `document_json` | `string` | The document being edited; "" = the saved one. JSON: [document](../../pipeline/v1/pipeline.schema.json) (`$defs/document`). |
| 3 | `max_side` | `int32` | The frame's longer side, in pixels. |
| 4 | `quality` | `int32` | JPEG quality, 1 to 100; 0 = the server's default. |
| 5 | `seq` | `int64` | Returned in the frame, so a client can drop frames that arrive late. |
| 6 | `truncate_at_node_id` | `string` | Render the chain only up to this step, not including it: the frame is then exactly the picture that step receives. Used while cropping. |
| 7 | `before` | `bool` | Render the unedited picture, for a before/after comparison. |
| 8 | `solo_lane_id` | `string` | Show this branch alone, over mid-grey. |
| 9 | `overlay_lane_id` | `string` | Tint this branch's mask red over the normal render. |
| 10 | `focus_lane_id` | `string` | Darken and drain of colour wherever this branch's mask does not reach. |
| 11 | `accept_shared_frame` | `bool` | PIPE-OPT-1: the client runs on the server's machine and can take the frame as raw pixels in shared memory (PreviewFrame.shared) in place of a JPEG. A server that cannot do so answers with the JPEG. |

### PreviewFrame

A rendered frame.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `jpeg` | `bytes` | The frame, as a JPEG. |
| 2 | `width` | `int32` | The frame's width in pixels. |
| 3 | `height` | `int32` | The frame's height in pixels. |
| 4 | `seq` | `int64` | The request's `seq`. |
| 5 | `render_ms` | `int32` | Time spent rendering and encoding, in milliseconds. |
| 6 | `base_width` | `int32` | Width of the unedited picture at full resolution, upright. |
| 7 | `base_height` | `int32` | Height of the unedited picture at full resolution, upright. |
| 8 | `display_width` | `int32` | Width, at full resolution, of what the frame shows (after crop and rotation). |
| 9 | `display_height` | `int32` | Height, at full resolution, of what the frame shows. |
| 10 | `base_to_canvas` | list of `double` | Maps a position in the unedited picture (0..1 on each axis) to frame pixels, for drawing mask handles over the frame: 9 values, a 3x3 matrix row by row. An older server may send the 6 values of a 2x3 matrix. |
| 11 | `pending_lane_ids` | list of `string` | Branches whose detected mask is still being computed. They were rendered as if absent; a MediaReadyEvent "mask" follows. |
| 12 | `shared` | [SharedFrame](#sharedframe) | PIPE-OPT-1: set in place of `jpeg` when the request accepted it. |
| 13 | `stages` | list of [PreviewStage](#previewstage) | PIPE-OPT-1: where `render_ms` went, in the order the stages ran. |

### PreviewStage

One timed stage of a preview render.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `name` | `string` | "base", "resume@<from>/<nodes>", a tool's id, "split", "colour run x<n>", "store", "fit", "pack" or "encode"; inside a split "fork", "lane steps", "lane mask", "lane box", "lane merge". |
| 2 | `ms` | `float` | Milliseconds. |
| 3 | `depth` | `int32` | 0 for a stage of the render itself; 1 and deeper for the parts of a split, which are already counted in the split's own stage. |

### SharedFrame

PIPE-OPT-1: a frame as raw pixels in a POSIX shared memory object, for
a client on the server's machine: nothing is encoded, sent or decoded.
The client opens `name`, maps `byte_count` bytes and unlinks the name;
the memory lives until it unmaps. A frame nobody collects is unlinked
by the server a few frames later.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `name` | `string` | The object's name, for shm_open. |
| 2 | `bytes_per_row` | `int32` | Bytes in each row of pixels. |
| 3 | `byte_count` | `int64` | bytes_per_row x the frame's height. |
| 4 | `pixel_format` | `string` | "bgrx8": four bytes a pixel, blue, green, red and one unused, sRGB. |

### MaskSourceStatus

The state of one detected mask source.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | The source: "subject", "sky", "people", "faces" or "prompt". |
| 2 | `backend` | `string` | What computes it: "vision", "onnx" or "database". |
| 3 | `model_path` | `string` | Where its model file is expected; "" when it needs none. |
| 4 | `available` | `bool` | It can be used on this machine. |
| 5 | `model_present` | `bool` | Its model file is there. |
| 6 | `loaded` | `bool` | Its model is loaded in memory. |
| 7 | `note` | `string` | Why it is unavailable, or another remark; "" otherwise. |

### MaskStatusResponse

The state of the detected-mask sources and their cache.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `sources` | list of [MaskSourceStatus](#masksourcestatus) | One entry for each detected source. |
| 2 | `cache_bytes` | `int64` | Size of the cached masks on disk, in bytes. |
| 3 | `cache_files` | `int32` | How many cached masks there are. |
| 4 | `pending` | `int32` | Detections queued or running. |
| 5 | `enabled` | `bool` | Detected masks are switched on in the server's configuration. |

### StepHistoryRequest

Where to move in the undo history.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `file_path` | `string` | The photograph. |
| 2 | `delta` | `int32` | Steps from the current position: -1 undoes, +1 redoes. |
| 3 | `index` | `int32` | The position to go to; read only when `use_index`. |
| 4 | `use_index` | `bool` | True: go to `index` and ignore `delta`. |

### HistoryStep

One step of the undo history.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `label` | `string` | What the edit did: "Rotate -2.5°". |
| 2 | `at` | `string` | When, as ISO-8601 in UTC. |

### HistorySnapshot

A named copy of the chain, kept beside the undo history.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | Its identifier. |
| 2 | `name` | `string` | Its name. |
| 3 | `at` | `string` | When it was saved, as ISO-8601 in UTC. |
| 4 | `node_count` | `int32` | How many top-level steps its chain has. |

### SnapshotRequest

An action on a snapshot.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `file_path` | `string` | The photograph. |
| 2 | `action` | `string` | "save", "restore", "rename" or "delete". |
| 3 | `name` | `string` | The name, for save and rename; "" on save = "Snapshot N". |
| 4 | `snapshot_id` | `string` | The snapshot, for restore, rename and delete. |

### ParamSpec

One parameter of a tool or a mask source: its type, limits and default.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | Its name in a chain's `params`. |
| 2 | `label` | `string` | Its name for people. |
| 3 | `kind` | `string` | "number", "integer", "enum", "bool", "text", "curve" or "strokes". |
| 4 | `min` | `double` | The lowest value (number, integer). |
| 5 | `max` | `double` | The highest value (number, integer). |
| 6 | `step` | `double` | The step between values a control should offer; 0 = continuous. |
| 7 | `default_value` | `double` | The default (number, integer). |
| 8 | `default_option` | `string` | The default (enum). |
| 9 | `options` | list of `string` | The values an enum takes. |
| 10 | `default_json` | `string` | The default of an array-valued kind, as JSON. A "curve" is [[x, y], ...]: 2 to 16 points with x strictly increasing in 0..1. "strokes" is [{r, e, p: [[x, y], ...]}, ...]: at most 200 brush strokes, positioned in the unedited picture. |
| 11 | `group` | `string` | Parameters sharing a group are shown one group at a time (the colour bands of HSL, the channels of Curves); "" = not grouped. |
| 12 | `presets` | list of [ParamPreset](#parampreset) | For an enum whose options are shortcuts for values of OTHER parameters: picking an option that has a preset sets those parameters. |
| 13 | `custom_option` | `string` | The option to select when a parameter named by a preset is changed by hand; "" = none. |
| 14 | `track_colors` | list of `string` | "#RRGGBB" colours for the slider's track, left to right; empty = a plain track. |

### ParamPreset

The parameter values an enum option stands for.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `option` | `string` | The option. |
| 2 | `values` | `map<string, double>` | Parameter name to value. |

### ToolDescriptor

One tool, or one mask source: what it is called, what it takes and
where it may be placed.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | Its name in a chain: a step's "tool", or a mask component's "source". |
| 2 | `label` | `string` | Its name for people. |
| 3 | `version` | `int32` | The version of its parameters this server writes. A chain carrying an older version is upgraded when it is read. |
| 4 | `params` | list of [ParamSpec](#paramspec) | Its parameters. |
| 5 | `category` | `string` | How the engine uses it: "geometry" (changes the picture's shape), "raster" (works on neighbouring pixels), "layer" (works pixel by pixel and can be blended), "mask" (a mask source) or "split" (starts branches). |
| 6 | `icon` | `string` | An SF Symbols icon name. |
| 7 | `lane_allowed` | `bool` | It may be used inside a branch. False for geometry: a branch must keep the picture's shape. |
| 8 | `resolution_dependent` | `bool` | Its result depends on the size of the picture it is given, so a small preview only approximates it. |
| 9 | `summary` | `string` | A one-line summary of a step's settings, with "{param:format}" placeholders. |
| 10 | `active_at_defaults` | `bool` | It changes the picture even with every parameter at its default. |
| 11 | `pick_hint` | `string` | Not empty: the tool has an eyedropper (PreviewService.PickParams), and this says what to click on. |
| 12 | `pick_drag` | `bool` | False: PickParams returns the values to set, for one click. True: it returns a weight for each parameter, and the client moves those parameters together in that ratio while the button is held. |

### ToolDescriptors

Everything a client needs to build its editing controls.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `tools` | list of [ToolDescriptor](#tooldescriptor) | The tools, by category and then by label. |
| 2 | `document_version` | `int32` | The document version this server writes. |
| 3 | `blend_modes` | list of `string` | The blend modes a step or a branch may use. |
| 4 | `mask_sources` | list of [ToolDescriptor](#tooldescriptor) | The mask sources a branch may use. |
| 5 | `export_default_format` | `string` | The export format used when a request names none. |
| 6 | `export_default_quality` | `int32` | The JPEG quality used when a request names none. |
| 7 | `export_denoise_available` | `bool` | AI denoise on export can be used. |
| 8 | `export_upscale_available` | `bool` | AI upscale on export can be used. |
| 9 | `pipeline_environment` | `string` | The CEL environment conditions are written in: "vurio.pipeline.v1". |
| 10 | `pipeline_minor` | `int32` | The pipeline specification this server reads is version 1.<minor>. |
| 11 | `features` | list of `string` | Everything a pipeline may require that this server has, as the names a pipeline file's `requires` uses: "tool.grain@1", "mask.sky@1", "blend.screen", "signal.iso", "field.source.iso". A tool or mask source is listed at its newest version and read at every older one. |
| 12 | `export_formats` | list of `string` | The formats ExportRendered can write here, in the order to offer them: "jpeg", "png", "tiff", then "heic", "webp" and "avif" when the server's encoders have them. |
| 13 | `working_space` | `string` | The space a chain's steps work in: "linear-srgb", linear light with the sRGB primaries (spec/pipeline/v1/rendering.md). |
| 14 | `engine_epoch` | `int32` | Raised whenever what a chain does to pixels changes. A render kept under another epoch is stale. |

### AdjustmentsFileRequest

One photograph, by path.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `file_path` | `string` | The photograph. |

### AdjustmentDocumentResponse

A photograph's saved edit.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `has_adjustments` | `bool` | False: the photograph has no edit. |
| 2 | `document_json` | `string` | The document; "" when there is none. JSON: [document](../../pipeline/v1/pipeline.schema.json) (`$defs/document`). |
| 3 | `render_revision` | `int32` | Counts the photograph's saved edits; a cached render belongs to one revision. 0 = no edit. |
| 4 | `display_width` | `int32` | Width of the edited picture at full resolution; 0 = unknown. |
| 5 | `display_height` | `int32` | Height of the edited picture at full resolution; 0 = unknown. |
| 6 | `sidecar_spooled` | `bool` | The sidecar file is queued until its folder can be reached. |
| 7 | `sidecar_path` | `string` | Where the sidecar file is: its place, or the queue. |
| 8 | `history_index` | `int32` | The current position in the undo history, counted from 0. |
| 9 | `history_steps` | list of [HistoryStep](#historystep) | The undo history, oldest first. |
| 10 | `snapshots` | list of [HistorySnapshot](#historysnapshot) | The named snapshots. |

### SetAdjustmentsRequest

An edit to save.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `file_path` | `string` | The photograph. |
| 2 | `document_json` | `string` | The complete document. An empty chain with no history deletes the edit. JSON: [document](../../pipeline/v1/pipeline.schema.json) (`$defs/document`). |
| 3 | `step_label` | `string` | What this edit did, for the history list: "Rotate -2.5°". |

### SetAdjustmentsResponse

The photograph's state after a save.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `success` | `bool` | False: nothing was saved; `error_message` says why. |
| 2 | `error_message` | `string` | Why the edit was refused; "" otherwise. |
| 3 | `render_revision` | `int32` | The new revision (see AdjustmentDocumentResponse.render_revision). |
| 4 | `display_width` | `int32` | Width of the edited picture at full resolution; 0 = unknown. |
| 5 | `display_height` | `int32` | Height of the edited picture at full resolution; 0 = unknown. |
| 6 | `sidecar_spooled` | `bool` | The sidecar file is queued until its folder can be reached. |
| 7 | `sidecar_path` | `string` | Where the sidecar file is: its place, or the queue. |
| 8 | `history_index` | `int32` | The current position in the undo history, counted from 0. |
| 9 | `history_steps` | list of [HistoryStep](#historystep) | The undo history, oldest first. |
| 10 | `snapshots` | list of [HistorySnapshot](#historysnapshot) | The named snapshots. |

### EditsRootRequest

One media location, by path.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `location_path` | `string` | The location's folder. |

### EditsRootResponse

Where a location's sidecar files are kept.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `edits_root` | `string` | The folder in use. |
| 2 | `is_default` | `bool` | True: it is the location itself. |
| 3 | `sidecar_count` | `int32` | How many sidecar files are in place for this location. |
| 4 | `spooled_count` | `int32` | How many are queued, waiting for the folder to be reachable. |

### SetEditsRootRequest

A new sidecar folder for a location.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `location_path` | `string` | The location's folder. |
| 2 | `edits_root` | `string` | The new folder; "" = the location itself. |

### SetEditsRootResponse

What changing the sidecar folder did.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `success` | `bool` | False: nothing was changed; `error_message` says why. |
| 2 | `error_message` | `string` | Why the change was refused; "" otherwise. |
| 3 | `moved` | `int32` | How many sidecar files were moved. |
| 4 | `failed` | `int32` | How many could not be moved. |
| 5 | `conflicting_location` | `string` | The location that already uses the folder or overlaps it, when that is why the change was refused. |

