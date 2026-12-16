import { createEffect, createSignal, For, onCleanup, onMount, Show, type Component } from 'solid-js';
import { t, tf } from '../i18n';
import { TabShell } from '../components/layout/TabShell';
import { PageHeader } from '../components/ui/PageHeader';
import { StaticConfigBlock } from '../components/ui/ConfigBlocks';
import { Button } from '../components/ui/Button';
import { RestartConfirmModal } from '../components/system/RestartConfirmModal';
import type { CpuCounters } from '../api/client';
import { appStatus, reloadStatus } from '../state/config';
import { cpuUsage, formatBytes, formatUptime, usedPercent, type CpuUsage } from '../state/deviceStats';
import { pushToast } from '../state/toast';

const LIVE_POLL_INTERVAL_MS = 2000;

const InfoRow: Component<{ label: string; value?: string; mono?: boolean; percent?: number }> = (props) => {
  const none = t('sysInfoNone') as string;
  return (
    <div class="py-2 px-3 rounded-[var(--radius-sm)] bg-white/[0.02] border border-transparent hover:border-[var(--color-border-subtle)]">
      <div class="flex items-center justify-between gap-3">
        <span class="text-[0.78rem] uppercase tracking-wider text-[var(--color-text-muted)] font-semibold">
          {props.label}
        </span>
        <span
          class={[
            'text-[0.88rem] text-[var(--color-text-primary)] text-right break-all',
            props.mono ? 'font-mono' : '',
          ].join(' ')}
        >
          {props.value || none}
        </span>
      </div>
      <Show when={props.percent !== undefined}>
        <div class="mt-2 h-1.5 rounded-full bg-white/[0.06] overflow-hidden">
          <div class="h-full rounded-full bg-[var(--color-accent)] transition-[width] duration-500" style={{ width: `${props.percent}%` }} />
        </div>
      </Show>
    </div>
  );
};

const percentText = (value: number) => `${value.toFixed(1)}%`;

const usageText = (total: number, free: number) =>
  `${formatBytes(total - free)} / ${formatBytes(total)} (${percentText(usedPercent(total, free))})`;

export const StatusPage: Component<{ onRestartRequest: () => void }> = (props) => {
  const [confirmOpen, setConfirmOpen] = createSignal(false);
  const [cpu, setCpu] = createSignal<CpuUsage | null>(null);
  let lastCpu: CpuCounters | undefined;

  createEffect(() => {
    const next = appStatus()?.cpu;
    if (!next) return;
    if (lastCpu) setCpu(cpuUsage(lastCpu, next));
    lastCpu = next;
  });

  // Live refresh only while this page is mounted.
  onMount(() => {
    const poll = () => {
      if (!document.hidden) void reloadStatus().catch(() => undefined);
    };
    poll();
    const timer = window.setInterval(poll, LIVE_POLL_INTERVAL_MS);
    onCleanup(() => window.clearInterval(timer));
  });

  const reload = async () => {
    try {
      await reloadStatus();
      pushToast(t('sysInfoReload') as string, 'success');
    } catch (err) {
      pushToast((err as Error).message, 'error');
    }
  };

  const memory = () => appStatus()?.memory;
  const rssi = () => {
    const value = appStatus()?.sta_rssi;
    return appStatus()?.wifi_connected && value ? `${value} dBm` : undefined;
  };
  const uptime = () => {
    const value = appStatus()?.uptime_s;
    return value === undefined ? undefined : formatUptime(value);
  };

  return (
    <TabShell>
      <PageHeader
        title={t('navStatus') as string}
        description={`${t('pageSubtitle')} ${t('sysInfoAutoRefresh')}`}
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
      <div class="divide-y divide-[var(--color-border-subtle)] mt-2">
        <StaticConfigBlock title={t('sectionStatusDevice') as string}>
          <div class="grid gap-2 sm:grid-cols-2 pt-2">
            <InfoRow label={t('sysInfoBoard') as string} value={appStatus()?.board} mono />
            <InfoRow
              label={t('sysInfoFirmwareVersion') as string}
              value={appStatus()?.firmware_version}
              mono
            />
          </div>
        </StaticConfigBlock>
        <StaticConfigBlock title={t('sectionStatusRuntime') as string}>
          <div class="grid gap-2 sm:grid-cols-2 pt-2">
            <Show when={appStatus()?.cpu}>
              <InfoRow label={t('sysInfoCpu') as string} value={cpu() ? percentText(cpu()!.total) : undefined} percent={cpu()?.total ?? 0} mono />
              <Show when={(cpu()?.cores.length ?? 0) > 1}>
                <For each={cpu()!.cores}>
                  {(value, core) => (
                    <InfoRow label={tf('sysInfoCpuCore', { core: core() })} value={percentText(value)} percent={value} mono />
                  )}
                </For>
              </Show>
            </Show>
            <InfoRow label={t('sysInfoUptime') as string} value={uptime()} mono />
            <InfoRow label={t('sysInfoResetReason') as string} value={appStatus()?.reset_reason} mono />
            <InfoRow label={t('sysInfoTasks') as string} value={appStatus()?.tasks?.toString()} mono />
          </div>
        </StaticConfigBlock>
        <Show when={memory()}>
          {(mem) => (
            <StaticConfigBlock title={t('configMemoryTitle') as string}>
              <div class="grid gap-2 sm:grid-cols-2 pt-2">
                <Show
                  when={mem().internal_total}
                  fallback={<InfoRow label={t('configInternalFree') as string} value={formatBytes(mem().internal_free)} mono />}
                >
                  {(total) => (
                    <InfoRow label={t('configInternalUsed') as string} value={usageText(total(), mem().internal_free)} percent={usedPercent(total(), mem().internal_free)} mono />
                  )}
                </Show>
                <Show
                  when={mem().psram_total}
                  fallback={
                    <Show when={mem().psram_total === undefined}>
                      <InfoRow label={t('configPsramFree') as string} value={formatBytes(mem().psram_free)} mono />
                    </Show>
                  }
                >
                  {(total) => (
                    <InfoRow label={t('configPsramUsed') as string} value={usageText(total(), mem().psram_free)} percent={usedPercent(total(), mem().psram_free)} mono />
                  )}
                </Show>
                <InfoRow label={t('configInternalMin') as string} value={formatBytes(mem().internal_min_free)} mono />
                <InfoRow label={t('configLargestBlock') as string} value={formatBytes(mem().internal_largest_block)} mono />
                <InfoRow label={t('configHttpStackFree') as string} value={formatBytes(mem().http_stack_free)} mono />
              </div>
            </StaticConfigBlock>
          )}
        </Show>
        <StaticConfigBlock title={t('sectionStatusNetwork') as string}>
          <div class="grid gap-2 sm:grid-cols-2 pt-2">
            <InfoRow
              label={t('sysInfoWifi') as string}
              value={
                appStatus()?.wifi_connected
                  ? (t('statusOnline') as string)
                  : appStatus()?.ap_active
                    ? (t('statusApActive') as string)
                    : (t('statusOffline') as string)
              }
            />
            <InfoRow label={t('sysInfoSsid') as string} value={appStatus()?.sta_ssid} mono />
            <InfoRow label={t('sysInfoRssi') as string} value={rssi()} mono />
            <InfoRow label={t('sysInfoIp') as string} value={appStatus()?.ip} mono />
            <InfoRow label={t('sysInfoMode') as string} value={appStatus()?.wifi_mode} mono />
            <InfoRow label={t('sysInfoApSsid') as string} value={appStatus()?.ap_ssid} mono />
            <InfoRow label={t('sysInfoApIp') as string} value={appStatus()?.ap_ip} mono />
          </div>
        </StaticConfigBlock>
        <StaticConfigBlock title={t('sectionStatusStorage') as string}>
          <div class="grid gap-2 sm:grid-cols-2 pt-2">
            <InfoRow
              label={t('sysInfoStorage') as string}
              value={appStatus()?.storage_base_path}
              mono
            />
          </div>
        </StaticConfigBlock>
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
