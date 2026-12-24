import { createEffect, createSignal, For, onSettled, Show, type Component } from 'solid-js';
import { t, tf } from '../i18n';
import { TabShell } from '../components/layout/TabShell';
import { PageHeader } from '../components/ui/PageHeader';
import { Button } from '../components/ui/Button';
import { RestartConfirmModal } from '../components/system/RestartConfirmModal';
import type { CpuCounters } from '../api/client';
import { appStatus, reloadStatus } from '../state/config';
import { cpuUsage, formatBytes, formatUptime, usedPercent, type CpuUsage } from '../state/deviceStats';
import { pushToast } from '../state/toast';

const LIVE_POLL_INTERVAL_MS = 2000;
const RING_RADIUS = 42;
const RING_CIRCUMFERENCE = 2 * Math.PI * RING_RADIUS;

const percentText = (value: number) => `${value.toFixed(1)}%`;

const usageShort = (total: number, free: number) =>
  `${formatBytes(total - free)} / ${formatBytes(total)}`;

/** Map STA RSSI (dBm) to 0–4 bars for a visual signal meter. */
const rssiBars = (rssi?: number): number => {
  if (rssi === undefined || rssi === 0) return 0;
  if (rssi >= -50) return 4;
  if (rssi >= -60) return 3;
  if (rssi >= -70) return 2;
  return 1;
};

const RingGauge: Component<{
  percent: number;
  label: string;
  detail?: string;
  tone?: string;
}> = (props) => {
  const clamped = () => Math.min(100, Math.max(0, props.percent));
  const offset = () => RING_CIRCUMFERENCE * (1 - clamped() / 100);
  return (
    <div class="status-ring">
      <div class="status-ring__wrap" style={{ '--status-ring': props.tone ?? 'var(--status-accent)' }}>
        <svg class="status-ring__svg" viewBox="0 0 100 100" aria-hidden="true">
          <circle class="status-ring__track" cx="50" cy="50" r={RING_RADIUS} />
          <circle
            class="status-ring__value"
            cx="50"
            cy="50"
            r={RING_RADIUS}
            stroke-dasharray={`${RING_CIRCUMFERENCE}`}
            stroke-dashoffset={`${offset()}`}
          />
        </svg>
        <div class="status-ring__center">
          <div class="status-ring__number">{percentText(clamped())}</div>
        </div>
      </div>
      <div class="status-ring__caption">{props.label}</div>
      <Show when={props.detail}>
        <div class="status-ring__detail">{props.detail}</div>
      </Show>
    </div>
  );
};

const KvRow: Component<{ label: string; value?: string }> = (props) => (
  <div class="status-kv__row">
    <span class="status-kv__label">{props.label}</span>
    <span class="status-kv__value">{props.value || (t('sysInfoNone') as string)}</span>
  </div>
);

const Chip: Component<{ label: string; value?: string }> = (props) => (
  <span class="status-chip">
    <span class="status-chip__label">{props.label}</span>
    <span class="status-chip__value">{props.value || (t('sysInfoNone') as string)}</span>
  </span>
);

export const StatusPage: Component<{ onRestartRequest: () => void }> = (props) => {
  const [confirmOpen, setConfirmOpen] = createSignal(false);
  const [cpu, setCpu] = createSignal<CpuUsage | null>(null);
  let lastCpu: CpuCounters | undefined;

  createEffect(
    () => appStatus()?.cpu,
    (next) => {
      if (!next) {
        lastCpu = undefined;
        setCpu(null);
        return;
      }
      if (lastCpu) setCpu(cpuUsage(lastCpu, next));
      lastCpu = next;
    },
  );

  onSettled(() => {
    const poll = () => {
      if (!document.hidden) void reloadStatus().catch(() => undefined);
    };
    poll();
    const timer = window.setInterval(poll, LIVE_POLL_INTERVAL_MS);
    return () => window.clearInterval(timer);
  });

  const reload = async () => {
    try {
      // Force a fresh DATA capacity sample; live polling keeps the 30s firmware cache.
      await reloadStatus({ fresh: true });
      pushToast(t('sysInfoReload') as string, 'success');
    } catch (err) {
      pushToast((err as Error).message, 'error');
    }
  };

  const memory = () => appStatus()?.memory;
  const hasCpu = () => !!appStatus()?.cpu;
  const hasPsramTotal = () => (memory()?.psram_total ?? 0) > 0;
  const showPsramFreeOnly = () => memory()?.psram_total === undefined;

  const connectionKind = (): 'online' | 'ap' | 'offline' => {
    if (appStatus()?.wifi_connected) return 'online';
    if (appStatus()?.ap_active) return 'ap';
    return 'offline';
  };

  const connectionLabel = () => {
    if (connectionKind() === 'online') return t('statusOnline') as string;
    if (connectionKind() === 'ap') return t('statusApActive') as string;
    return t('statusOffline') as string;
  };

  const glow = () => {
    if (connectionKind() === 'online') return 'var(--status-good)';
    if (connectionKind() === 'ap') return 'var(--status-warn)';
    return 'var(--status-bad)';
  };

  const connectionBlurb = () => {
    if (connectionKind() === 'online') {
      const ssid = appStatus()?.sta_ssid;
      return ssid
        ? `${t('sysInfoSsid') as string} · ${ssid}`
        : (t('sysInfoAutoRefresh') as string);
    }
    if (connectionKind() === 'ap') {
      return `${t('sysInfoApSsid') as string} · ${appStatus()?.ap_ssid || (t('sysInfoNone') as string)}`;
    }
    return t('sysInfoAutoRefresh') as string;
  };

  const rssi = () => {
    const value = appStatus()?.sta_rssi;
    return appStatus()?.wifi_connected && value ? value : undefined;
  };

  const uptime = () => {
    const value = appStatus()?.uptime_s;
    return value === undefined ? undefined : formatUptime(value);
  };

  const signalLevel = () => rssiBars(rssi());
  const disk = () => {
    const value = appStatus()?.disk;
    return value && value.total_bytes > 0 ? value : undefined;
  };

  return (
    <TabShell>
      <PageHeader
        title={t('navStatus') as string}
        description={t('sysInfoAutoRefresh') as string}
        actions={
          <>
            <Button size="sm" variant="secondary" onClick={reload}>
              {t('sysInfoReload')}
            </Button>
            <Button size="sm" variant="secondary" onClick={() => setConfirmOpen(true)}>
              {t('sysInfoRestart')}
            </Button>
          </>
        }
      />

      <div class="status-cockpit">
        <section class="status-cockpit__hero" style={{ '--status-glow': glow() }}>
          <div>
            <p class="status-cockpit__eyebrow">
              <span class="status-cockpit__live" />
              {t('sectionStatusNetwork')}
            </p>
            <h3 class="status-cockpit__state">{connectionLabel()}</h3>
            <p class="status-cockpit__state-sub">{connectionBlurb()}</p>

            <div class="status-cockpit__hero-metrics">
              <div class="status-cockpit__metric">
                <span class="status-cockpit__metric-label">{t('sysInfoIp')}</span>
                <span class="status-cockpit__metric-value status-cockpit__metric-value--lg">
                  {appStatus()?.ip || (t('sysInfoNone') as string)}
                </span>
              </div>
              <div class="status-cockpit__metric">
                <span class="status-cockpit__metric-label">{t('sysInfoUptime')}</span>
                <span class="status-cockpit__metric-value status-cockpit__metric-value--lg">
                  {uptime() || (t('sysInfoNone') as string)}
                </span>
              </div>
              <div class="status-cockpit__metric">
                <span class="status-cockpit__metric-label">{t('sysInfoMode')}</span>
                <span class="status-cockpit__metric-value">
                  {appStatus()?.wifi_mode || (t('sysInfoNone') as string)}
                </span>
              </div>
            </div>
          </div>

          <aside class="status-cockpit__hero-side">
            <div>
              <span class="status-cockpit__metric-label">{t('sysInfoRssi')}</span>
              <div class="status-cockpit__signal" aria-hidden="true">
                <For each={[0, 1, 2, 3]}>
                  {(bar) => (
                    <span
                      class={{
                        'status-cockpit__signal-bar': true,
                        'is-on': signalLevel() > bar,
                      }}
                      style={{ height: `${0.55 + bar * 0.45}rem` }}
                    />
                  )}
                </For>
              </div>
              <div class="status-cockpit__metric-value" style={{ 'margin-top': '0.55rem' }}>
                {rssi() !== undefined ? `${rssi()} dBm` : (t('sysInfoNone') as string)}
              </div>
            </div>

            <div class="status-kv">
              <Show when={appStatus()?.ap_active}>
                <KvRow label={t('sysInfoApSsid') as string} value={appStatus()?.ap_ssid} />
                <KvRow label={t('sysInfoApIp') as string} value={appStatus()?.ap_ip} />
              </Show>
              <Show when={!appStatus()?.ap_active && appStatus()?.wifi_connected}>
                <KvRow label={t('sysInfoSsid') as string} value={appStatus()?.sta_ssid} />
              </Show>
              <Show when={!appStatus()?.ap_active && !appStatus()?.wifi_connected}>
                <KvRow label={t('sysInfoWifi') as string} value={t('statusOffline') as string} />
              </Show>
            </div>
          </aside>
        </section>

        <div class="status-cockpit__grid">
          <Show when={hasCpu()}>
            <section class="status-tile status-tile--span-5">
              <h4 class="status-tile__title">{t('sysInfoCpu')}</h4>
              <div class="status-tile__gauges">
                <RingGauge
                  percent={cpu()?.total ?? 0}
                  label={t('sysInfoCpu') as string}
                  tone="var(--status-accent)"
                />
              </div>
              <Show when={(cpu()?.cores.length ?? 0) > 1}>
                <div class="status-core-bars">
                  <For each={cpu()!.cores}>
                    {(value, core) => (
                      <div>
                        <div class="status-core-bar__head">
                          <span>{tf('sysInfoCpuCore', { core: core() })}</span>
                          <span class="font-mono">{percentText(value)}</span>
                        </div>
                        <div class="status-core-bar__track">
                          <div class="status-core-bar__fill" style={{ width: `${value}%` }} />
                        </div>
                      </div>
                    )}
                  </For>
                </div>
              </Show>
              <div class="status-chips">
                <Chip label={t('sysInfoTasks') as string} value={appStatus()?.tasks?.toString()} />
                <Chip
                  label={t('sysInfoRuntimeReady') as string}
                  value={
                    appStatus()?.runtime_ready
                      ? (t('sysInfoRuntimeReadyOn') as string)
                      : (t('sysInfoRuntimeReadyOff') as string)
                  }
                />
                <Chip label={t('sysInfoResetReason') as string} value={appStatus()?.reset_reason} />
              </div>
            </section>
          </Show>

          <Show when={memory()}>
            {(mem) => (
              <section
                class={[
                  'status-tile',
                  hasCpu() ? 'status-tile--span-7' : 'status-tile--span-8',
                ].join(' ')}
              >
                <h4 class="status-tile__title">{t('configMemoryTitle')}</h4>
                <div class="status-tile__gauges">
                  <Show
                    when={mem().internal_total}
                    fallback={
                      <div class="status-kv" style={{ width: '100%' }}>
                        <KvRow
                          label={t('configInternalFree') as string}
                          value={formatBytes(mem().internal_free)}
                        />
                      </div>
                    }
                  >
                    {(total) => (
                      <RingGauge
                        percent={usedPercent(total(), mem().internal_free)}
                        label={t('configInternalUsed') as string}
                        detail={usageShort(total(), mem().internal_free)}
                        tone="var(--status-cyan)"
                      />
                    )}
                  </Show>
                  <Show when={hasPsramTotal()}>
                    <RingGauge
                      percent={usedPercent(mem().psram_total!, mem().psram_free)}
                      label={t('configPsramUsed') as string}
                      detail={usageShort(mem().psram_total!, mem().psram_free)}
                      tone="var(--status-good)"
                    />
                  </Show>
                  <Show when={showPsramFreeOnly()}>
                    <div class="status-kv" style={{ 'min-width': '10rem' }}>
                      <KvRow
                        label={t('configPsramFree') as string}
                        value={formatBytes(mem().psram_free)}
                      />
                    </div>
                  </Show>
                </div>
                <div class="status-chips">
                  <Chip
                    label={t('configInternalMin') as string}
                    value={formatBytes(mem().internal_min_free)}
                  />
                  <Chip
                    label={t('configLargestBlock') as string}
                    value={formatBytes(mem().internal_largest_block)}
                  />
                  <Chip
                    label={t('configHttpStackFree') as string}
                    value={formatBytes(mem().http_stack_free)}
                  />
                </div>
              </section>
            )}
          </Show>

          <Show when={!hasCpu()}>
            <section class="status-tile status-tile--span-4">
              <h4 class="status-tile__title">{t('sectionStatusRuntime')}</h4>
              <div class="status-cockpit__metric">
                <span class="status-cockpit__metric-label">{t('sysInfoUptime')}</span>
                <span class="status-cockpit__metric-value status-cockpit__metric-value--lg">
                  {uptime() || (t('sysInfoNone') as string)}
                </span>
              </div>
              <div class="status-chips">
                <Chip label={t('sysInfoTasks') as string} value={appStatus()?.tasks?.toString()} />
                <Chip
                  label={t('sysInfoRuntimeReady') as string}
                  value={
                    appStatus()?.runtime_ready
                      ? (t('sysInfoRuntimeReadyOn') as string)
                      : (t('sysInfoRuntimeReadyOff') as string)
                  }
                />
                <Chip label={t('sysInfoResetReason') as string} value={appStatus()?.reset_reason} />
              </div>
            </section>
          </Show>
        </div>

        <div class="status-meta">
          <div class="status-meta__card">
            <h4 class="status-tile__title">{t('sectionStatusDevice')}</h4>
            <div class="status-kv">
              <KvRow label={t('sysInfoBoard') as string} value={appStatus()?.board} />
              <KvRow
                label={t('sysInfoFirmwareVersion') as string}
                value={appStatus()?.firmware_version}
              />
            </div>
          </div>
          <div class="status-meta__card">
            <h4 class="status-tile__title">{t('sectionStatusStorage')}</h4>
            <p class="status-meta__path">
              {appStatus()?.storage_base_path || (t('sysInfoNone') as string)}
            </p>
            <Show when={disk()}>
              {(info) => (
                <div class="status-tile__gauges" style={{ 'margin-top': '0.85rem', 'justify-content': 'flex-start' }}>
                  <RingGauge
                    percent={usedPercent(info().total_bytes, info().free_bytes)}
                    label={t('sysInfoDiskUsed') as string}
                    detail={usageShort(info().total_bytes, info().free_bytes)}
                    tone="var(--status-warn)"
                  />
                  <div class="status-kv" style={{ 'min-width': '10rem', flex: '1 1 12rem' }}>
                    <KvRow label={t('sysInfoDiskFree') as string} value={formatBytes(info().free_bytes)} />
                    <p class="status-cockpit__state-sub" style={{ 'margin-top': '0.55rem', 'font-size': '0.75rem' }}>
                      {t('sysInfoDiskHint')}
                    </p>
                  </div>
                </div>
              )}
            </Show>
          </div>
        </div>
      </div>

      <RestartConfirmModal
        open={confirmOpen()}
        onClose={() => setConfirmOpen(false)}
        onConfirm={() => {
          setConfirmOpen(false);
          props.onRestartRequest();
        }}
      />
    </TabShell>
  );
};
