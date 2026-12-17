/// <reference types="astro/client" />
/// <reference path="../node_modules/@astrojs/starlight/virtual-internal.d.ts" />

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
