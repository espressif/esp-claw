// @ts-check
import { defineConfig } from "astro/config";
import starlight from "@astrojs/starlight";
import { execSync } from "node:child_process";
import { fileURLToPath } from "url";

import starlightThemeNova from "starlight-theme-nova";
import astroD2 from "astro-d2";
import { satteri } from "@astrojs/markdown-satteri";
import { satteriDocLinks } from "./src/plugins/satteri-doc-links.ts";

const BASE = "/";
const DEFAULT_VERSIONS_URL = "https://dl.espressif.com/AE/esp-claw/website/version.json";

function resolveDocRef() {
  const envRef = process.env.PUBLIC_DOC_REF?.trim();
  if (envRef) {
    const envType = process.env.PUBLIC_DOC_REF_TYPE?.trim() === "tag" ? "tag" : "branch";
    return { ref: envRef, type: envType };
  }
  try {
    const tag = execSync("git describe --tags --exact-match", {
      stdio: ["ignore", "pipe", "ignore"],
    })
      .toString()
      .trim();
    if (tag) return { ref: tag, type: "tag" };
  } catch {}
  try {
    const branch = execSync("git symbolic-ref --short HEAD", {
      stdio: ["ignore", "pipe", "ignore"],
    })
      .toString()
      .trim();
    if (branch) return { ref: branch, type: "branch" };
  } catch {}
  return { ref: "master", type: "branch" };
}

const docRef = resolveDocRef();

export default defineConfig({
  base: BASE,
  site: "https://esp-claw.com",
  integrations: [
    astroD2(),
    starlight({
      title: "ESP-Claw Docs",
      favicon: "/favicon.ico",
      lastUpdated: true,
      social: [
        {
          icon: "github",
          label: "GitHub",
          href: "https://github.com/espressif/esp-claw",
        },
        {
          icon: "rocket",
          label: "Flash via Browser",
          href: "/en/flash/",
        }
      ],
      sidebar: [
        {
          label: "Tutorial",
          translations: {
            en: "Tutorial",
            "zh-CN": "使用指南",
          },
          items: [
            { slug: "tutorial", label: "Welcome", translations: { en: "Welcome", "zh-CN": "欢迎" } }, // `index.mdx`
            { slug: "tutorial/supported-list" },
            { slug: "tutorial/bom" },
            { slug: "tutorial/assemble" },
            { slug: "tutorial/get-started" },
            { slug: "tutorial/first-interactions", translations: { en: "First interactions", "zh-CN": "上手体验" } },
            { slug: "tutorial/web-config" },
            { slug: "tutorial/skills-lab" },
            { slug: "tutorial/faq" },
          ],
        },
        {
          label: "Reference",
          items: [
            {
              label: "Project Architecture",
              translations: {
                en: "Project Architecture",
                "zh-CN": "项目架构",
              },
              items: [
                { autogenerate: { directory: "reference-project" } },
              ]
            },
            {
              label: "Core",
              translations: {
                en: "Core",
                "zh-CN": "核心 Core",
              },
              items: [
                { autogenerate: { directory: "reference-core" } },
              ]
            },
            {
              label: "Lua Modules",
              translations: {
                en: "Lua Modules",
                "zh-CN": "Lua 模块",
              },
              items: [
                { slug: "reference-lua"},
                { slug: "reference-lua/implement-module" },
                { slug: "reference-lua/im" },
                { slug: "reference-lua/packages" },
                { slug: "reference-lua/agent" },
                { slug: "reference-lua/llm-inspect" },
                { slug: "reference-lua/storage" },
                { slug: "reference-lua/system" },
                { slug: "reference-lua/scheduler" },
                { slug: "reference-lua/http" },
                { slug: "reference-lua/web-search" },
                { slug: "reference-lua/router" },
                { slug: "reference-lua/mcp" },
                { slug: "reference-lua/runtime" },
                { slug: "reference-lua/lua-modules" },
              ]
            },
            {
              label: "C API",
              translations: {
                en: "C API",
                "zh-CN": "C API 参考",
              },
              items: [
                { autogenerate: { directory: "reference-api" } },
              ]
            },
          ],
          translations: {
            en: "Reference",
            "zh-CN": "开发参考",
          },
        },
      ],
      customCss: ["./src/styles/starlight.css"],
      defaultLocale: "en",
      locales: {
        en: {
          label: "English",
          lang: "en",
        },
        "zh-cn": {
          label: "中文",
          lang: "zh-CN",
        },
      },
      components: {
        SiteTitle: "./src/components/DocsSiteTitle.astro",
        Sidebar: "./src/components/Sidebar.astro",
        Header: "./src/components/DocsHeader.astro",
        MobileMenuFooter: "./src/components/DocsMobileMenuFooter.astro",
      },
      plugins: [
        starlightThemeNova(),
      ],
    }),
  ],
  compressHTML: true,
  markdown: {
    processor: satteri({
      mdastPlugins: [satteriDocLinks({ base: BASE })],
    }),
  },
  vite: {
    define: {
      __DOC_REF__: JSON.stringify(docRef.ref),
      __DOC_REF_TYPE__: JSON.stringify(docRef.type),
      __DOC_VERSIONS_URL__: JSON.stringify(
        process.env.PUBLIC_DOC_VERSIONS_URL?.trim() || DEFAULT_VERSIONS_URL,
      ),
    },
    resolve: {
      alias: {
        "@": fileURLToPath(new URL("./src", import.meta.url)),
      },
    },
  },
});
