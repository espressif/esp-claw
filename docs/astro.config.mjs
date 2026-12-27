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
    astroD2({ experimental: { useD2js: true } }),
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
          label: "Get Started",
          translations: {
            en: "Get Started",
            "zh-CN": "快速开始",
          },
          collapsed: true,
          items: [
            { slug: "get-started", label: "Welcome", translations: { en: "Welcome", "zh-CN": "欢迎" } },
            { slug: "get-started/hardware" },
            { slug: "get-started/flash-and-setup" },
            { slug: "get-started/first-interactions" },
            { slug: "get-started/breadboard-diy" },
          ],
        },
        {
          label: "Guides",
          translations: {
            en: "Guides",
            "zh-CN": "使用指南",
          },
          collapsed: true,
          items: [
            {
              label: "Using ESP-Claw",
              translations: {
                en: "Using ESP-Claw",
                "zh-CN": "日常使用与管理",
              },
              items: [
                { slug: "guides/web-console" },
                { slug: "guides/models-and-channels" },
                { slug: "guides/memory-and-persona" },
                { slug: "guides/skills-lab" },
                { slug: "guides/upgrade-and-backup" },
              ],
            },
            {
              label: "Building with ESP-Claw",
              translations: {
                en: "Building with ESP-Claw",
                "zh-CN": "自动化与生态创作",
              },
              items: [
                { slug: "guides/lua-scripting" },
                { slug: "guides/automation-and-rules" },
                { slug: "guides/create-skills" },
                { slug: "guides/create-apps" },
                { slug: "guides/mcp-integration" },
              ],
            },
            {
              label: "Support",
              translations: {
                en: "Support",
                "zh-CN": "排障与支持",
              },
              items: [
                { slug: "guides/troubleshooting" },
              ],
            },
          ],
        },
        {
          label: "Develop",
          translations: {
            en: "Develop",
            "zh-CN": "开发与架构",
          },
          collapsed: true,
          items: [
            {
              label: "Firmware Development",
              translations: {
                en: "Firmware Development",
                "zh-CN": "源码开发与扩展",
              },
              items: [
                { slug: "develop/build-from-source" },
                { slug: "develop/porting-new-board" },
                { slug: "develop/extend-lua-module" },
                { slug: "develop/applications" },
              ],
            },
            {
              label: "Architecture",
              translations: {
                en: "Architecture",
                "zh-CN": "系统架构与设计原理",
              },
              items: [
                { slug: "develop/architecture/overview" },
                { slug: "develop/architecture/boot-and-storage" },
                { slug: "develop/architecture/agent-and-memory" },
                { slug: "develop/architecture/event-router" },
                { slug: "develop/architecture/security-model" },
              ],
            },
            {
              label: "Community",
              translations: {
                en: "Community",
                "zh-CN": "开源社区",
              },
              items: [
                { slug: "develop/contributing" },
              ],
            },
          ],
        },
        {
          label: "Reference",
          translations: {
            en: "Reference",
            "zh-CN": "参考手册",
          },
          collapsed: true,
          items: [
            {
              label: "System & Hardware",
              translations: {
                en: "System & Hardware",
                "zh-CN": "系统与硬件规格",
              },
              items: [
                { slug: "reference/hardware-matrix" },
                { slug: "reference/configuration" },
                { slug: "reference/console-cli" },
              ],
            },
            {
              label: "Lua Runtime",
              translations: {
                en: "Lua Runtime",
                "zh-CN": "Lua 运行时",
              },
              items: [
                { slug: "reference/lua", label: "Overview", translations: { en: "Overview", "zh-CN": "模块总览" } },
                { slug: "reference/lua/runtime" },
              ],
            },
            {
              label: "Lua Module APIs",
              translations: {
                en: "Lua Module APIs",
                "zh-CN": "Lua 模块 API",
              },
              collapsed: true,
              items: [
                { autogenerate: { directory: "reference/lua/modules" } },
              ],
            },
            {
              label: "C API Reference",
              translations: {
                en: "C API Reference",
                "zh-CN": "C API 参考",
              },
              collapsed: true,
              items: [
                { autogenerate: { directory: "reference/c-api" } },
              ],
            },
          ],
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
