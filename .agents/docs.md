# Documentation Guide

Use this guide when a task changes user-visible behavior, public APIs, supported hardware, native services, Lua modules, setup flows, or examples in the docs site.

## Scope and Triggers

- End-user documentation lives under `docs/src/content/docs/` organized into four top-level groups: `get-started/`, `guides/`, `develop/`, and `reference/`. Edit `docs/src/content/docs/zh-cn/` first, then mirror the change in `docs/src/content/docs/en/`.
- After changing core behavior (boot/runtime flow, router, memory, sessions, Lua modules and Lua-facing APIs, board support, CLI/setup steps), update every page that no longer matches the code, however small the change.
- Prefer updating an existing page. Add a new page only when the feature matters to typical users and has no natural home.
- Before editing, search docs and implementation for the current source of truth, e.g. `rg -n "<feature>" docs/src/content/docs components application/edge_agent`, and reuse the heading, table, admonition and example shape of existing pages on similar topics.

## Native Services and Lua Modules

- When a documented native service changes, update its existing page under `develop/architecture/` or `reference/`. New native services get no dedicated page unless they represent a broader pattern, workflow or integration style; otherwise mention them in overview/reference pages.
- Lua module API pages under `reference/lua/modules/` are generated from `components/lua_modules/*/README.md` by `pnpm run generate-lua-reference`; they are gitignored and must not be edited by hand.
- When adding, removing, or changing any `lua_module_*` or `lua_driver_*` component, keep its `README.md` accurate and update `reference/lua/index.mdx` / `reference/lua/runtime.mdx` if runtime rules change. Do not create standalone hand-written pages per module unless the user asks.

## C API Reference

- `reference/c-api/` pages are generated from public header Doxygen comments by `pnpm run generate-api-reference`; they are gitignored and must not be edited by hand.
- Coverage is the `INPUT` list in `docs/doxygen/Doxyfile`; keep `.patterns-docs_api` in `.gitlab/ci/rules.yml` and the docs preview rule in `.gitlab/ci/deploy.yml` in sync when adding directories or Lua module READMEs.
- Fix API wording in the header comments (see [c.md](coding_styles/c.md)). CI runs the generator with `--fail-on-warning`, so Doxygen warnings fail the doc build.

## Multilingual Alignment

- Every change in one language is mirrored in the other, keeping the same file structure, headings, list shape, tables, admonitions and code block placement.
- Line alignment is mandatory: a blank line in one language is blank in the other, and every text line has a text line at the same position in the other language.
- Make small mirrored edits instead of rewriting one language; large asymmetric rewrites break line alignment.

## Writing Style

- Write for users, not for maintainers debugging internals.
- Describe only observable, implemented behavior; no planned features or speculative APIs.
- Prefer explicit paths, component names, and commands; link source code with `docs/src/components/LinkToSource.astro` instead of raw repository URLs.
- Mark conditional behavior clearly when it depends on Kconfig, board support, hardware presence, or build configuration.
- Keep examples short and runnable where possible.

## Validation

```bash
cd docs
pnpm run generate-api-reference --fail-on-warning
pnpm run generate-lua-reference
pnpm run check:doc-lines
pnpm run build
```

`check:doc-lines` is required whenever multilingual docs change; `build` catches MDX, frontmatter, link, and component usage problems. If either fails, fix the docs instead of weakening the checks.
