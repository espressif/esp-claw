import { DialogFrame } from '../ui/DialogFrame';
import { Menu } from 'lucide-solid';
import { createEffect, createSignal, onCleanup, type Component, type JSX } from 'solid-js';
import { Sidebar, navigationLabel } from './Sidebar';
import { StatusBar } from './StatusBar';
import { ShellContext, type MobileHeader } from './ShellContext';
import { t } from '../../i18n';
import { confirmTabSwitch, type TabId } from '../../state/dirty';
import { createCompactLayout, createMobilePanel } from '../../state/responsive';

const SIDEBAR_STORAGE_KEY = 'esp-claw-sidebar-collapsed';
type LayoutProps = { currentTab: TabId; onSelectTab: (id: TabId) => void; children: JSX.Element };

export const Layout: Component<LayoutProps> = (props) => {
  const compact = createCompactLayout();
  const navigation = createMobilePanel();
  const [collapsed, setCollapsed] = createSignal(
    (() => {
      try {
        return localStorage.getItem(SIDEBAR_STORAGE_KEY) === '1';
      } catch {
        return false;
      }
    })(),
  );
  const [header, setHeader] = createSignal<MobileHeader>();
  const [footer, setFooter] = createSignal<HTMLDivElement>();
  createEffect(() => {
    try {
      localStorage.setItem(SIDEBAR_STORAGE_KEY, collapsed() ? '1' : '0');
    } catch {
      /* Storage is optional. */
    }
  });
  createEffect(() => {
    if (!compact() && navigation.open()) navigation.close();
  });
  createEffect(() => {
    const element = footer();
    if (!element) return;
    const update = () =>
      document.documentElement.style.setProperty(
        '--app-footer-height',
        `${element.offsetHeight}px`,
      );
    const observer = new ResizeObserver(update);
    observer.observe(element);
    update();
    onCleanup(() => {
      observer.disconnect();
      document.documentElement.style.removeProperty('--app-footer-height');
    });
  });
  const select = (next: TabId) => {
    if (next !== props.currentTab && !confirmTabSwitch()) return;
    navigation.close(() => props.onSelectTab(next));
  };
  return (
    <ShellContext.Provider value={{ setHeader, footer }}>
      <div class="app-shell">
        <DialogFrame
          open={navigation.open()}
          onClose={() => navigation.close()}
          class="navigation-dialog"
          label={t('pageTitle')}
        >
          <Sidebar
            current={props.currentTab}
            onSelect={select}
            collapsed={false}
            onToggleCollapsed={() => undefined}
            mobileOpen={navigation.open()}
            onCloseMobile={() => navigation.close()}
          />
        </DialogFrame>
        <Sidebar
          current={props.currentTab}
          onSelect={select}
          collapsed={collapsed()}
          onToggleCollapsed={() => setCollapsed(!collapsed())}
        />
        <div class="app-column">
          <StatusBar
            title={header()?.title ?? t(navigationLabel(props.currentTab))}
            leadingSlot={
              header()?.leading ?? (
                <button
                  type="button"
                  class="shell-icon compact-only"
                  aria-label={t('openMenu')}
                  aria-expanded={navigation.open()}
                  onClick={navigation.show}
                >
                  <Menu size={20} />
                </button>
              )
            }
            actions={header()?.actions}
          />
          <main class={`app-main ${props.currentTab === 'webim' ? 'app-main-chat' : ''}`}>
            <div class={`app-page ${props.currentTab === 'webim' ? 'app-page-chat' : ''}`}>
              {props.children}
            </div>
          </main>
          <div class="app-footer" ref={setFooter} />
        </div>
      </div>
    </ShellContext.Provider>
  );
};
