# Vurio specification

Everything needed to write edits for Vurio and to talk to its server,
for a person or an AI agent holding this folder and nothing else.

| You want to | Read |
|---|---|
| Write a recipe: a look, a fix, an adaptive edit with knobs and conditions | `pipeline/v1/README.md`, then `pipeline/v1/pipeline.schema.json` for the tools |
| Know exactly what a step does to the pixels | `pipeline/v1/rendering.md` |
| Know what a condition can read | `pipeline/v1/environment.yaml` |
| Call the server: check a file, apply a recipe, edit one photograph, export | `api/v1/README.md`, then `api/v1/reference.md` |
| Generate a client | `api/v1/dedup.proto` |

## For an agent asked to "make my photos look like ..."

1. The answer is a **pipeline file**. Writing one needs no connection to
   anything: `pipeline/v1/README.md` has the format, the wiring rules and
   worked examples, and the schema describes every tool and parameter in
   words, with units and directions.
2. Prefer few steps with gentle values. Put what depends on the
   photograph behind a condition (`when`) or a driver that follows a
   scene signal, and give the user one or two knobs (`parameters`) for
   what is a matter of taste.
3. If you can reach a server, check the file with
   `RecipesService.ImportRecipes` and `check_only`, then apply it to a
   test photograph and look at the result before handing it over.
4. If you cannot, validate the file against `pipeline.schema.json` and
   re-read the wiring rules; hand the file to the user to import in the
   app.
