import type { Lang } from "./locales";

export interface ChromeStrings {
  navHome: string;
  navDocs: string;
  navSkillsLab: string;
  navGitHub: string;
  navCta: string;
  versionSwitcherLabel: string;
  versionGroupTags: string;
  versionGroupBranches: string;
  versionCurrent: string;
  footerTerms: string;
  footerPrivacy: string;
  footerTermsLink: string;
  footerPrivacyLink: string;
}

const en: ChromeStrings = {
  navHome: "Home",
  navDocs: "Documents",
  navSkillsLab: "Skills Lab",
  navGitHub: "GitHub",
  navCta: "Get Started",
  versionSwitcherLabel: "Version",
  versionGroupTags: "Tags",
  versionGroupBranches: "Branches",
  versionCurrent: "Current",
  footerTerms: "Terms",
  footerTermsLink: "https://www.espressif.com/en/content/terms-use",
  footerPrivacy: "Privacy",
  footerPrivacyLink: "https://www.espressif.com/en/content/privacy",
};

const zhCn: ChromeStrings = {
  navHome: "首页",
  navDocs: "文档",
  navSkillsLab: "Skills Lab",
  navGitHub: "GitHub",
  navCta: "开始使用",
  versionSwitcherLabel: "版本",
  versionGroupTags: "标签",
  versionGroupBranches: "分支",
  versionCurrent: "当前",
  footerTerms: "条款",
  footerTermsLink: "https://www.espressif.com/zh-hans/content/terms-use",
  footerPrivacy: "隐私",
  footerPrivacyLink: "https://www.espressif.com/zh-hans/content/privacy",
};

const table: Record<Lang, ChromeStrings> = {
  en,
  "zh-cn": zhCn,
};

export function getChromeStrings(lang: Lang): ChromeStrings {
  return table[lang] ?? table.en;
}
