import { BookOpen, ExternalLink, CodeXml, House, Languages, MoreHorizontal } from '../ui/icons';
import { For } from 'solid-js';
import { currentLocale, LOCALES, setLocale, t } from '../../i18n';
import { PopupMenu } from '../ui/PopupMenu';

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
      <PopupMenu
        label={t('moreOptions')}
        triggerClass="shell-icon shell-more"
        trigger={
          <>
            <MoreHorizontal size={20} class="compact-only" />
            <Languages size={18} class="desktop-only" />
            <span class="desktop-only">
              {LOCALES.find((item) => item.id === currentLocale())?.label}
            </span>
          </>
        }
      >
        {(close) => (
          <>
            <div role="group" aria-label={t('languageLabel')}>
              <div class="shell-menu-label">{t('languageLabel')}</div>
              <For each={LOCALES}>
                {(locale) => (
                  <button
                    type="button"
                    role="menuitemradio"
                    tabindex={-1}
                    aria-checked={locale.id === currentLocale() ? 'true' : 'false'}
                    class="shell-menu-item"
                    onClick={() => {
                      setLocale(locale.id);
                      close(true);
                    }}
                  >
                    <span>{locale.label}</span>
                    <span aria-hidden="true">{locale.id === currentLocale() ? '✓' : ''}</span>
                  </button>
                )}
              </For>
            </div>
            <div role="separator" class="shell-menu-separator" />
            <For each={links()}>
              {(link) => (
                <a
                  role="menuitem"
                  tabindex={-1}
                  href={link.href}
                  target="_blank"
                  rel="noreferrer"
                  class="shell-menu-item"
                  onKeyDown={(event) => {
                    if (event.key === ' ') {
                      event.preventDefault();
                      event.currentTarget.click();
                    }
                  }}
                  onClick={() => close(true)}
                >
                  <span class="inline-flex items-center gap-2">
                    <link.icon size={16} />
                    {link.label}
                  </span>
                  <ExternalLink size={13} />
                </a>
              )}
            </For>
          </>
        )}
      </PopupMenu>
    </div>
  );
}
