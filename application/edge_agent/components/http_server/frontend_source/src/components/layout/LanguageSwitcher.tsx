import { DropdownMenu } from '@kobalte/core/dropdown-menu';
import { BookOpen, ExternalLink, CodeXml, House, Languages, MoreHorizontal } from 'lucide-solid';
import { For } from 'solid-js';
import { currentLocale, LOCALES, setLocale, t, type Locale } from '../../i18n';

export function LanguageSwitcher() {
  const links = () => [
    { href: `https://esp-claw.com/${currentLocale()}/`, label: t('externalHome'), icon: House },
    {
      href: `https://esp-claw.com/${currentLocale()}/tutorial`,
      label: t('externalDocs'),
      icon: BookOpen,
    },
    { href: 'https://github.com/espressif/esp-claw', label: t('externalGithub'), icon: CodeXml },
  ];
  return (
    <div class="shell-tools">
      <For each={links()}>
        {(link) => (
          <a
            href={link.href}
            target="_blank"
            rel="noreferrer"
            class="shell-icon desktop-only"
            aria-label={link.label}
          >
            <link.icon size={18} />
          </a>
        )}
      </For>
      <DropdownMenu placement="bottom-end" gutter={6}>
        <DropdownMenu.Trigger class="shell-icon shell-more" aria-label={t('moreOptions')}>
          <MoreHorizontal size={20} class="compact-only" />
          <Languages size={18} class="desktop-only" />
          <span class="desktop-only">
            {LOCALES.find((item) => item.id === currentLocale())?.label}
          </span>
        </DropdownMenu.Trigger>
        <DropdownMenu.Portal>
          <DropdownMenu.Content class="shell-menu">
            <DropdownMenu.Group>
              <DropdownMenu.GroupLabel class="shell-menu-label">
                {t('languageLabel')}
              </DropdownMenu.GroupLabel>
              <DropdownMenu.RadioGroup
                value={currentLocale()}
                onChange={(value) => setLocale(value as Locale)}
              >
                <For each={LOCALES}>
                  {(locale) => (
                    <DropdownMenu.RadioItem class="shell-menu-item" value={locale.id}>
                      <span>{locale.label}</span>
                      <DropdownMenu.ItemIndicator>✓</DropdownMenu.ItemIndicator>
                    </DropdownMenu.RadioItem>
                  )}
                </For>
              </DropdownMenu.RadioGroup>
            </DropdownMenu.Group>
            <DropdownMenu.Separator class="shell-menu-separator" />
            <For each={links()}>
              {(link) => (
                <DropdownMenu.Item
                  as="a"
                  href={link.href}
                  target="_blank"
                  rel="noreferrer"
                  class="shell-menu-item"
                >
                  <span class="inline-flex items-center gap-2">
                    <link.icon size={16} />
                    {link.label}
                  </span>
                  <ExternalLink size={13} />
                </DropdownMenu.Item>
              )}
            </For>
          </DropdownMenu.Content>
        </DropdownMenu.Portal>
      </DropdownMenu>
    </div>
  );
}
