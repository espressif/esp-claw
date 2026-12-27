# Contributing to ESP-Claw

Thank you for contributing to ESP-Claw! Whether you are fixing a bug, adding a board port, writing a Lua module, sharing a Skill, or improving documentation, this guide covers the repository workflow.

## Ways to Contribute

- **Bug reports & feature requests**: open a GitHub Issue or vote/share ideas via the links in [README.md](./README.md).
- **Firmware & C components (`application/`, `components/`)**: follow [.agents/coding_styles/c.md](./.agents/coding_styles/c.md) and [.agents/build-and-test.md](./.agents/build-and-test.md). Build at least the affected board configuration before submitting.
- **Rust Agent Core (`agent-framework/`)**: see [agent-framework/CONTRIBUTING.md](./agent-framework/CONTRIBUTING.md) and [.agents/coding_styles/rust.md](./.agents/coding_styles/rust.md) for toolchain versions, tests, and public API checks.
- **Board ports (`application/edge_agent/boards/`)**: follow the [Porting a New Board](https://esp-claw.com/en/develop/porting-new-board/) guide using ESP Board Manager (`idf.py bmgr`).
- **Lua modules (`components/lua_modules/`)**: follow [.agents/spec/lua-module-spec.md](./.agents/spec/lua-module-spec.md) and document exact APIs, limits, and cleanup contracts in the module's `README.md`.
- **Community Skills & Apps**: publish directly from your device to [Skills Lab](https://skills-lab.esp-claw.com) or open a PR to [esp-claw-skills-lab](https://github.com/espressif/esp-claw-skills-lab).

## Documentation Checks

End-user documentation lives under `docs/src/content/docs/{en,zh-cn}/`. C API docs are generated from public headers via Doxygen, and Lua module API pages are generated from `components/lua_modules/*/README.md`.

Before opening a documentation PR, run:

```bash
cd docs
pnpm run generate-api-reference --fail-on-warning
pnpm run generate-lua-reference
pnpm run check:doc-lines
pnpm run build
```

See [.agents/docs.md](./.agents/docs.md) for bilingual line-alignment and writing rules.

## Interactive Architecture Models

When modifying system boundaries or component ownership, update and validate the LikeC4 models in `pages/architecture/`:

```bash
cd pages/architecture
corepack pnpm install --frozen-lockfile
corepack pnpm validate
corepack pnpm build
```
