/// <reference types="astro/client" />

// Starlight resolves these virtual imports to the configured components at build time.
declare module "virtual:starlight/components/LanguageSelect" {
  const component: typeof import("@astrojs/starlight/components/LanguageSelect.astro").default;
  export default component;
}
declare module "virtual:starlight/components/MobileMenuFooter" {
  const component: typeof import("@astrojs/starlight/components/MobileMenuFooter.astro").default;
  export default component;
}
declare module "virtual:starlight/components/MobileMenuToggle" {
  const component: typeof import("@astrojs/starlight/components/MobileMenuToggle.astro").default;
  export default component;
}
declare module "virtual:starlight/components/Search" {
  const component: typeof import("@astrojs/starlight/components/Search.astro").default;
  export default component;
}
declare module "virtual:starlight/components/SiteTitle" {
  const component: typeof import("@astrojs/starlight/components/SiteTitle.astro").default;
  export default component;
}
declare module "virtual:starlight/components/SocialIcons" {
  const component: typeof import("@astrojs/starlight/components/SocialIcons.astro").default;
  export default component;
}
declare module "virtual:starlight/components/ThemeSelect" {
  const component: typeof import("@astrojs/starlight/components/ThemeSelect.astro").default;
  export default component;
}

interface ImportMetaEnv {
  readonly PUBLIC_DOC_REF?: string;
  readonly PUBLIC_DOC_REF_TYPE?: string;
  readonly PUBLIC_DOC_VERSIONS_URL?: string;
  readonly PUBLIC_DOC_SOURCECODE_REPO?: string;
  readonly PUBLIC_DOC_SOURCECODE_REFS?: string;
}

declare const __DOC_REF__: string;
declare const __DOC_REF_TYPE__: "branch" | "tag";
declare const __DOC_VERSIONS_URL__: string;
