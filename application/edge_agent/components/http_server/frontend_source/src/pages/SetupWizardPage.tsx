import {
  For,
  Show,
  batch,
  createMemo,
  createSignal,
  Match,
  onCleanup,
  onMount,
  Switch,
  type Component,
} from 'solid-js';
import { createStore } from 'solid-js/store';
import { generate } from 'lean-qr';
import type { AppConfig, WechatLoginStatus } from '../api/client';
import {
  cancelWechatLogin,
  diffConfigPatch,
  pollWechatLoginStatus,
  startWechatLogin,
} from '../api/client';
import { LanguageSwitcher } from '../components/layout/LanguageSwitcher';
import { Banner } from '../components/ui/Banner';
import { Button } from '../components/ui/Button';
import { TextInput } from '../components/ui/FormField';
import { LabelLink } from '../components/ui/LabelLink';
import { getProviderLinks } from '../constants/externalLinks';
import { WECHAT_DEFAULT_BASE_URL, WECHAT_DEFAULT_CDN_BASE_URL } from '../constants/wechat';
import { SearchFields, type SearchConfig } from '../components/system/SearchFields';
import { t } from '../i18n';
import {
  appConfig,
  ensureConfigGroups,
  saveConfig,
  configGeneration,
  componentAvailable,
  appStatus,
} from '../state/config';
import { pushToast } from '../state/toast';

type TabId =
  | 'status'
  | 'basic'
  | 'llm'
  | 'im'
  | 'webreq'
  | 'memory'
  | 'webim'
  | 'services'
  | 'skills'
  | 'files';

type SetupWizardPageProps = {
  onRestartRequest: (targetTab: TabId) => void;
};

type ProviderKey =
  | 'openai'
  | 'bailian'
  | 'deepseek'
  | 'anthropic'
  | 'kimi_global'
  | 'kimi_cn'
  | 'minimax_global'
  | 'minimax_cn'
  | 'openai_compatible'
  | 'anthropic_compatible';
type PlatformId = 'wechat' | 'feishu' | 'qq' | 'telegram';

type LlmForm = {
  llm_api_key: string;
  llm_model: string;
  llm_timeout_ms: string;
  llm_max_tokens: string;
  llm_backend_type: string;
  llm_endpoint_provider: string;
  llm_base_url: string;
  llm_auth_type: string;
  llm_default_image_max_bytes: string;
  llm_max_tokens_field: string;
  llm_reasoning_effort: string;
  llm_supports_tools: string;
  llm_supports_vision: string;
  llm_image_remote_url_only: string;
};

type ImForm = {
  wechat_token: string;
  wechat_base_url: string;
  wechat_cdn_base_url: string;
  wechat_account_id: string;
  qq_app_id: string;
  qq_app_secret: string;
  feishu_app_id: string;
  feishu_app_secret: string;
  tg_bot_token: string;
};

type SearchForm = SearchConfig & {
  search_http_allowlist: string;
};

type ProviderPreset = {
  llm_backend_type: string;
  llm_endpoint_provider: string;
  llm_base_url: string;
  llm_auth_type: string;
  llm_default_image_max_bytes: string;
  llm_max_tokens_field: string;
  llm_reasoning_effort?: string;
  llm_supports_tools: string;
  llm_supports_vision: string;
  llm_image_remote_url_only: string;
  llm_model: string;
};

const PROVIDER_PRESETS: Record<ProviderKey, ProviderPreset> = {
  openai: {
    llm_backend_type: 'openai_responses',
    llm_endpoint_provider: 'static',
    llm_base_url: 'https://api.openai.com/v1',
    llm_auth_type: 'bearer',
    llm_default_image_max_bytes: '524288',
    llm_max_tokens_field: 'max_output_tokens',
    llm_reasoning_effort: 'medium',
    llm_supports_tools: 'true',
    llm_supports_vision: 'true',
    llm_image_remote_url_only: 'false',
    llm_model: 'gpt-5.6-sol',
  },
  bailian: {
    llm_backend_type: 'openai_compatible',
    llm_endpoint_provider: 'static',
    llm_base_url: 'https://dashscope.aliyuncs.com/compatible-mode/v1',
    llm_auth_type: 'bearer',
    llm_default_image_max_bytes: '524288',
    llm_max_tokens_field: 'max_tokens',
    llm_supports_tools: 'true',
    llm_supports_vision: 'true',
    llm_image_remote_url_only: 'false',
    llm_model: 'qwen3.6-plus',
  },
  deepseek: {
    llm_backend_type: 'openai_compatible',
    llm_endpoint_provider: 'static',
    llm_base_url: 'https://api.deepseek.com',
    llm_auth_type: 'bearer',
    llm_default_image_max_bytes: '524288',
    llm_max_tokens_field: 'max_completion_tokens',
    llm_supports_tools: 'true',
    llm_supports_vision: 'false',
    llm_image_remote_url_only: 'false',
    llm_model: 'deepseek-v4-pro',
  },
  anthropic: {
    llm_backend_type: 'anthropic_compatible',
    llm_endpoint_provider: 'static',
    llm_base_url: 'https://api.anthropic.com/v1',
    llm_auth_type: 'api-key',
    llm_default_image_max_bytes: '524288',
    llm_max_tokens_field: 'max_tokens',
    llm_supports_tools: 'true',
    llm_supports_vision: 'true',
    llm_image_remote_url_only: 'false',
    llm_model: 'claude-sonnet-4-6',
  },
  kimi_global: {
    llm_backend_type: 'openai_compatible',
    llm_endpoint_provider: 'static',
    llm_base_url: 'https://api.moonshot.ai/v1',
    llm_auth_type: 'bearer',
    llm_default_image_max_bytes: '524288',
    llm_max_tokens_field: 'max_completion_tokens',
    llm_supports_tools: 'true',
    llm_supports_vision: 'true',
    llm_image_remote_url_only: 'false',
    llm_model: 'kimi-k2.6',
  },
  kimi_cn: {
    llm_backend_type: 'openai_compatible',
    llm_endpoint_provider: 'static',
    llm_base_url: 'https://api.moonshot.cn/v1',
    llm_auth_type: 'bearer',
    llm_default_image_max_bytes: '524288',
    llm_max_tokens_field: 'max_completion_tokens',
    llm_supports_tools: 'true',
    llm_supports_vision: 'true',
    llm_image_remote_url_only: 'false',
    llm_model: 'kimi-k2.6',
  },
  minimax_global: {
    llm_backend_type: 'anthropic_compatible',
    llm_endpoint_provider: 'static',
    llm_base_url: 'https://api.minimax.io/anthropic/v1',
    llm_auth_type: 'api-key',
    llm_default_image_max_bytes: '524288',
    llm_max_tokens_field: 'max_tokens',
    llm_supports_tools: 'true',
    llm_supports_vision: 'true',
    llm_image_remote_url_only: 'false',
    llm_model: 'MiniMax-M3',
  },
  minimax_cn: {
    llm_backend_type: 'anthropic_compatible',
    llm_endpoint_provider: 'static',
    llm_base_url: 'https://api.minimaxi.com/anthropic/v1',
    llm_auth_type: 'api-key',
    llm_default_image_max_bytes: '524288',
    llm_max_tokens_field: 'max_tokens',
    llm_supports_tools: 'true',
    llm_supports_vision: 'true',
    llm_image_remote_url_only: 'false',
    llm_model: 'MiniMax-M3',
  },
  openai_compatible: {
    llm_backend_type: 'openai_compatible',
    llm_endpoint_provider: 'static',
    llm_base_url: 'https://api.openai.com/v1',
    llm_auth_type: 'bearer',
    llm_default_image_max_bytes: '524288',
    llm_max_tokens_field: 'max_completion_tokens',
    llm_supports_tools: 'true',
    llm_supports_vision: 'true',
    llm_image_remote_url_only: 'false',
    llm_model: 'gpt-5.4',
  },
  anthropic_compatible: {
    llm_backend_type: 'anthropic_compatible',
    llm_endpoint_provider: 'static',
    llm_base_url: 'https://api.anthropic.com/v1',
    llm_auth_type: 'api-key',
    llm_default_image_max_bytes: '524288',
    llm_max_tokens_field: 'max_tokens',
    llm_supports_tools: 'true',
    llm_supports_vision: 'true',
    llm_image_remote_url_only: 'false',
    llm_model: 'claude-sonnet-4-6',
  },
};

const PRESET_BUTTONS: ProviderKey[] = [
  'openai',
  'bailian',
  'deepseek',
  'anthropic',
  'kimi_global',
  'kimi_cn',
  'minimax_global',
  'minimax_cn',
  'openai_compatible',
  'anthropic_compatible',
];

const PLATFORM_ORDER: PlatformId[] = ['wechat', 'feishu', 'qq', 'telegram'];

function llmFromConfig(config: Partial<AppConfig>): LlmForm {
  return {
    llm_api_key: config.llm_api_key ?? '',
    llm_model: config.llm_model ?? '',
    llm_timeout_ms: config.llm_timeout_ms ?? '',
    llm_max_tokens: config.llm_max_tokens ?? '',
    llm_backend_type: config.llm_backend_type ?? '',
    llm_endpoint_provider: config.llm_endpoint_provider || 'static',
    llm_base_url: config.llm_base_url ?? '',
    llm_auth_type: config.llm_auth_type ?? '',
    llm_default_image_max_bytes: config.llm_default_image_max_bytes ?? '',
    llm_max_tokens_field: config.llm_max_tokens_field ?? '',
    llm_reasoning_effort: config.llm_reasoning_effort ?? 'medium',
    llm_supports_tools: config.llm_supports_tools ?? 'false',
    llm_supports_vision: config.llm_supports_vision ?? 'false',
    llm_image_remote_url_only: config.llm_image_remote_url_only ?? 'false',
  };
}

function imFromConfig(config: Partial<AppConfig>): ImForm {
  return {
    wechat_token: config.wechat_token ?? '',
    wechat_base_url: config.wechat_base_url ?? '',
    wechat_cdn_base_url: config.wechat_cdn_base_url ?? '',
    wechat_account_id: config.wechat_account_id ?? '',
    qq_app_id: config.qq_app_id ?? '',
    qq_app_secret: config.qq_app_secret ?? '',
    feishu_app_id: config.feishu_app_id ?? '',
    feishu_app_secret: config.feishu_app_secret ?? '',
    tg_bot_token: config.tg_bot_token ?? '',
  };
}

function searchFromConfig(config: Partial<AppConfig>): SearchForm {
  return {
    search_provider: config.search_provider ?? 'tavily',
    search_bocha_key: config.search_bocha_key ?? '',
    search_brave_key: config.search_brave_key ?? '',
    search_tavily_key: config.search_tavily_key ?? '',
    search_http_allowlist: config.search_http_allowlist ?? '',
  };
}

function llmToPatch(form: LlmForm): Partial<AppConfig> {
  return {
    llm_api_key: form.llm_api_key.trim(),
    llm_model: form.llm_model.trim(),
    llm_timeout_ms: form.llm_timeout_ms.trim(),
    llm_max_tokens: form.llm_max_tokens.trim(),
    llm_backend_type: form.llm_backend_type.trim(),
    llm_endpoint_provider: form.llm_endpoint_provider.trim(),
    llm_base_url: form.llm_base_url.trim(),
    llm_auth_type: form.llm_auth_type.trim(),
    llm_default_image_max_bytes: form.llm_default_image_max_bytes.trim(),
    llm_max_tokens_field: form.llm_max_tokens_field.trim(),
    llm_reasoning_effort: form.llm_reasoning_effort.trim(),
    llm_supports_tools: form.llm_supports_tools,
    llm_supports_vision: form.llm_supports_vision,
    llm_image_remote_url_only: form.llm_image_remote_url_only,
  };
}

function imToPatch(form: ImForm): Partial<AppConfig> {
  return {
    wechat_token: form.wechat_token,
    wechat_base_url: form.wechat_base_url.trim(),
    wechat_cdn_base_url: form.wechat_cdn_base_url.trim(),
    wechat_account_id: form.wechat_account_id.trim(),
    qq_app_id: form.qq_app_id.trim(),
    qq_app_secret: form.qq_app_secret,
    feishu_app_id: form.feishu_app_id.trim(),
    feishu_app_secret: form.feishu_app_secret,
    tg_bot_token: form.tg_bot_token.trim(),
  };
}

function searchToPatch(form: SearchForm): Partial<AppConfig> {
  return {
    search_provider: form.search_provider,
    search_bocha_key: form.search_bocha_key.trim(),
    search_brave_key: form.search_brave_key.trim(),
    search_tavily_key: form.search_tavily_key.trim(),
    search_http_allowlist: form.search_http_allowlist.trim(),
  };
}

function isAdvancedProvider(key: ProviderKey): boolean {
  return key === 'openai_compatible' || key === 'anthropic_compatible';
}

function providerLabel(key: ProviderKey): string {
  switch (key) {
    case 'openai':
      return t('llmProviderOpenai') as string;
    case 'bailian':
      return t('setupLlmProviderBailian') as string;
    case 'deepseek':
      return t('llmProviderDeepSeek') as string;
    case 'anthropic':
      return t('llmProviderAnthropic') as string;
    case 'kimi_global':
      return t('llmProviderKimiGlobal') as string;
    case 'kimi_cn':
      return t('llmProviderKimiCn') as string;
    case 'minimax_global':
      return t('llmProviderMinimaxGlobal') as string;
    case 'minimax_cn':
      return t('llmProviderMinimaxCn') as string;
    case 'openai_compatible':
      return t('llmProviderOpenaiCompatible') as string;
    case 'anthropic_compatible':
      return t('llmProviderAnthropicCompatible') as string;
  }
}

function selectedPlatformsFromForm(form: ImForm): PlatformId[] {
  const out: PlatformId[] = [];
  if (isWechatConfiguredLikeIm(form)) {
    out.push('wechat');
  }
  if (form.feishu_app_id.trim() || form.feishu_app_secret.trim()) out.push('feishu');
  if (form.qq_app_id.trim() || form.qq_app_secret.trim()) out.push('qq');
  if (form.tg_bot_token.trim()) out.push('telegram');
  return out;
}

function platformLabel(id: PlatformId): string {
  switch (id) {
    case 'wechat':
      return t('imWechatTitle') as string;
    case 'feishu':
      return t('imFeishuTitle') as string;
    case 'qq':
      return t('imQqTitle') as string;
    case 'telegram':
      return t('imTelegramTitle') as string;
  }
}

function isWechatConfiguredLikeIm(form: ImForm): boolean {
  const token = form.wechat_token.trim();
  const baseUrl = form.wechat_base_url.trim();
  const cdnBaseUrl = form.wechat_cdn_base_url.trim();
  const accountId = form.wechat_account_id.trim();
  const normalizedAccountId = accountId.toLowerCase();

  const onlyDefaultPrefill =
    !token && !!baseUrl && !!cdnBaseUrl && (!accountId || normalizedAccountId === 'default');

  if (onlyDefaultPrefill) return false;
  return !!token || !!accountId;
}

function isHttpUrl(value: string): boolean {
  try {
    const url = new URL(value);
    return url.protocol === 'http:' || url.protocol === 'https:';
  } catch {
    return false;
  }
}

function isTelegramToken(value: string): boolean {
  return /^\d+:[A-Za-z0-9_-]{20,}$/.test(value);
}

const WechatWizardPanel: Component<{
  configured: boolean;
  accountId: string;
  onConfigured: (data: WechatLoginStatus) => void;
}> = (props) => {
  const [status, setStatus] = createSignal<WechatLoginStatus | null>(null);
  const [busy, setBusy] = createSignal(false);
  const [error, setError] = createSignal<string | null>(null);
  let canvasRef: HTMLCanvasElement | undefined;
  let pollTimer: ReturnType<typeof setTimeout> | null = null;

  const stopPolling = () => {
    if (pollTimer) {
      clearTimeout(pollTimer);
      pollTimer = null;
    }
  };

  const renderQr = (data?: string) => {
    if (!canvasRef) return;
    if (!data) {
      canvasRef.getContext('2d')?.clearRect(0, 0, canvasRef.width, canvasRef.height);
      return;
    }
    try {
      generate(data).toCanvas(canvasRef);
    } catch {
      /* ignore render errors */
    }
  };

  const applyStatus = (data: WechatLoginStatus) => {
    setStatus(data);
    setError(null);
    renderQr(data.qr_data_url);
    if (data.completed && data.token) {
      stopPolling();
      props.onConfigured(data);
    }
  };

  const poll = async () => {
    try {
      const data = await pollWechatLoginStatus();
      applyStatus(data);
      if (data.active && !data.completed) {
        pollTimer = setTimeout(poll, 1500);
      }
    } catch (err) {
      setError((err as Error).message);
      stopPolling();
    }
  };

  onMount(() => {
    void poll();
  });

  onCleanup(stopPolling);

  const startLogin = async () => {
    setBusy(true);
    setError(null);
    stopPolling();
    try {
      const data = await startWechatLogin('', true);
      applyStatus(data);
      pollTimer = setTimeout(poll, 1000);
    } catch (err) {
      setError((err as Error).message);
    } finally {
      setBusy(false);
    }
  };

  const cancelLogin = async () => {
    setBusy(true);
    setError(null);
    stopPolling();
    try {
      await cancelWechatLogin();
      setStatus({ status: 'cancelled', message: t('wechatLoginCancelledMsg') as string });
      renderQr('');
    } catch (err) {
      setError((err as Error).message);
    } finally {
      setBusy(false);
    }
  };

  const statusText = () => {
    const s = status()?.status;
    return s ? (t('wechatLoginStatusPrefix') as string) + s : (t('wechatLoginStatus') as string);
  };

  return (
    <div class="flex flex-col gap-4 mt-4">
      <Show
        when={!props.configured}
        fallback={
          <Banner kind="success">
            <div class="flex flex-wrap items-center justify-between gap-2">
              <span>{t('setupWechatConfigured')}</span>
              <span class="font-mono text-[0.8rem] text-[var(--color-text-primary)]">
                AccountID: {props.accountId || (t('sysInfoNone') as string)}
              </span>
            </div>
          </Banner>
        }
      >
        <>
          <div class="flex items-center justify-between gap-3 flex-wrap">
            <p class="text-[0.82rem] text-[var(--color-text-muted)] m-0">{statusText()}</p>
            <div class="flex gap-2">
              <Button size="sm" variant="secondary" onClick={startLogin} disabled={busy()}>
                {t('wechatLoginGenerate')}
              </Button>
              <Button
                size="sm"
                variant="secondary"
                onClick={cancelLogin}
                disabled={busy() || !status()?.active}
              >
                {t('wechatLoginCancel')}
              </Button>
            </div>
          </div>

          <Banner kind="error" message={error() ?? undefined} />

          <Show when={status()?.qr_data_url}>
            <div class="flex flex-col items-center gap-2 py-2">
              <canvas
                ref={canvasRef}
                class="block w-full max-w-[200px] rounded-xl bg-white p-2.5"
                style={{ 'image-rendering': 'pixelated' }}
              />
              <a
                href={status()!.qr_data_url!}
                target="_blank"
                rel="noopener noreferrer"
                class="text-[0.82rem] text-[var(--color-accent-soft)] hover:underline"
              >
                {t('wechatLoginOpenLink')}
              </a>
            </div>
          </Show>
        </>
      </Show>
    </div>
  );
};

export const SetupWizardPage: Component<SetupWizardPageProps> = (props) => {
  const [step, setStep] = createSignal(0);
  const [loading, setLoading] = createSignal(true);
  const [saving, setSaving] = createSignal(false);
  const [error, setError] = createSignal<string | null>(null);
  const [llmForm, setLlmForm] = createStore<LlmForm>(llmFromConfig({}));
  const [imForm, setImForm] = createStore<ImForm>(imFromConfig({}));
  const [searchForm, setSearchForm] = createStore<SearchForm>(searchFromConfig({}));
  const [provider, setProvider] = createSignal<ProviderKey>('openai');
  const [selectedPlatforms, setSelectedPlatforms] = createSignal<PlatformId[]>([]);
  const [wechatAdvancedOpen, setWechatAdvancedOpen] = createSignal(false);
  const isWechatConfigured = createMemo(() => isWechatConfiguredLikeIm(imForm));

  let llmBaseline: Partial<AppConfig> = {};
  let imBaseline: Partial<AppConfig> = {};
  let searchBaseline: Partial<AppConfig> = {};

  onMount(async () => {
    setLoading(true);
    setError(null);

    {
      const offsetMin = new Date().getTimezoneOffset();
      const absH = Math.floor(Math.abs(offsetMin) / 60);
      const absM = Math.abs(offsetMin) % 60;
      const sign = offsetMin >= 0 ? '' : '-';
      const tz = `UTC${sign}${absH}${absM ? ':' + String(absM).padStart(2, '0') : ''}`;
      await saveConfig({ time_timezone: tz }).catch(() => {
        console.error('Failed to save time_timezone to config');
      });
    }

    try {
      await ensureConfigGroups(['llm', 'im', 'search']);
      batch(() => {
        const config = appConfig();
        const nextLlm = llmFromConfig(config);
        const nextIm = imFromConfig(config);
        const hasAnyLlmConfig = [
          nextLlm.llm_api_key,
          nextLlm.llm_model,
          nextLlm.llm_backend_type,
          nextLlm.llm_base_url,
        ].some((value) => value.trim().length > 0);
        setLlmForm(nextLlm);
        setImForm(nextIm);
        const nextSearch = searchFromConfig(config);
        setSearchForm(nextSearch);
        llmBaseline = llmToPatch(nextLlm);
        imBaseline = imToPatch(nextIm);
        searchBaseline = searchToPatch(nextSearch);
        // Keep the stored baseline so repaired URLs are saved with this step.
        setImForm('wechat_base_url', nextIm.wechat_base_url.trim() || WECHAT_DEFAULT_BASE_URL);
        setImForm(
          'wechat_cdn_base_url',
          nextIm.wechat_cdn_base_url.trim() || WECHAT_DEFAULT_CDN_BASE_URL,
        );
        setSelectedPlatforms(
          selectedPlatformsFromForm(nextIm).filter((id) => componentAvailable('im.' + id)),
        );
        setWechatAdvancedOpen(
          !!(nextIm.wechat_token || nextIm.wechat_base_url || nextIm.wechat_account_id),
        );
        if (!hasAnyLlmConfig) {
          applyPreset('openai');
        }
      });
    } catch (err) {
      setError((err as Error).message);
    } finally {
      setLoading(false);
    }
  });

  const steps = createMemo(() => [
    { title: t('setupStepLlm') as string, description: t('setupStepLlmDesc') as string },
    { title: t('setupStepIm') as string, description: t('setupStepImDesc') as string },
    { title: t('setupStepSearch') as string, description: t('setupStepSearchDesc') as string },
    { title: t('setupStepDone') as string, description: t('setupStepDoneDesc') as string },
  ]);

  const remainingPlatforms = createMemo(() =>
    PLATFORM_ORDER.filter(
      (id) => componentAvailable('im.' + id) && !selectedPlatforms().includes(id),
    ),
  );
  const providerLinks = createMemo(() => getProviderLinks(provider()));

  const applyPreset = (key: ProviderKey) => {
    const preset = PROVIDER_PRESETS[key];
    setProvider(key);
    setLlmForm('llm_backend_type', preset.llm_backend_type);
    setLlmForm('llm_endpoint_provider', preset.llm_endpoint_provider);
    setLlmForm('llm_base_url', preset.llm_base_url);
    setLlmForm('llm_auth_type', preset.llm_auth_type);
    setLlmForm('llm_default_image_max_bytes', preset.llm_default_image_max_bytes);
    setLlmForm('llm_max_tokens_field', preset.llm_max_tokens_field);
    setLlmForm('llm_reasoning_effort', preset.llm_reasoning_effort ?? 'medium');
    setLlmForm('llm_supports_tools', preset.llm_supports_tools);
    setLlmForm('llm_supports_vision', preset.llm_supports_vision);
    setLlmForm('llm_image_remote_url_only', preset.llm_image_remote_url_only);
    setLlmForm('llm_model', preset.llm_model);
  };

  const next = () => setStep((value) => Math.min(value + 1, steps().length - 1));
  const prev = () => setStep((value) => Math.max(value - 1, 0));

  const savePatch = async (
    full: Partial<AppConfig>,
    baseline: Partial<AppConfig>,
    onSaved: () => void,
  ) => {
    const version = configGeneration();
    const patch = diffConfigPatch(full, baseline);
    if (Object.keys(patch).length === 0) {
      onSaved();
      next();
      return;
    }
    setSaving(true);
    setError(null);
    try {
      const result = await saveConfig(patch);
      if (version !== configGeneration()) return;
      onSaved();
      pushToast(
        result.requires_restart
          ? t('configRestartRequired')
          : result.inactive
            ? t('configInactive')
            : result.unavailable
              ? t('configUnavailable')
              : (t('setupSavedStep') as string),
        'success',
      );
      next();
    } catch (err) {
      const message = (err as Error).message;
      setError(message);
      pushToast(message, 'error', 5000);
    } finally {
      setSaving(false);
    }
  };

  const saveLlm = async () => {
    const requiredFields: Array<[string, string]> = [[llmForm.llm_model, t('llmModel') as string]];
    if (!llmForm.llm_endpoint_provider || llmForm.llm_endpoint_provider === 'static') {
      requiredFields.push([llmForm.llm_base_url, t('llmBaseUrl') as string]);
      if (llmForm.llm_auth_type !== 'none') {
        requiredFields.push([llmForm.llm_api_key, t('llmApiKey') as string]);
      }
    }

    if (isAdvancedProvider(provider())) {
      requiredFields.push([llmForm.llm_backend_type, t('llmBackend') as string]);
      requiredFields.push([llmForm.llm_max_tokens_field, t('llmMaxTokensField') as string]);
    }

    const missing = requiredFields.filter(([value]) => !value.trim()).map(([, label]) => label);

    if (missing.length > 0) {
      const message = (t('llmValidationRequiredFields') as string).replace(
        '{fields}',
        missing.join(' / '),
      );
      setError(message);
      pushToast(message, 'error', 5000);
      return;
    }

    const full = llmToPatch(llmForm);
    await savePatch(full, llmBaseline, () => {
      llmBaseline = full;
    });
  };

  const validatePlatform = (label: string, fields: Array<[string, string]>) => {
    const hasAny = fields.some(([value]) => value.trim().length > 0);
    if (!hasAny) return null;
    const missing = fields.filter(([value]) => value.trim().length === 0).map(([, name]) => name);
    if (missing.length === 0) return null;
    return (t('imValidationIncompletePlatform') as string)
      .replace('{platform}', label)
      .replace('{fields}', missing.join(' / '));
  };

  const saveIm = async () => {
    const selected = new Set(selectedPlatforms());
    const message =
      (selected.has('wechat')
        ? (() => {
            if (!isWechatConfiguredLikeIm(imForm)) {
              return t('setupWechatLoginRequired') as string;
            }

            const token = imForm.wechat_token.trim();
            const baseUrl = imForm.wechat_base_url.trim();
            const cdnBaseUrl = imForm.wechat_cdn_base_url.trim();
            const accountId = imForm.wechat_account_id.trim();
            const normalizedAccountId = accountId.toLowerCase();

            const onlyDefaultPrefill =
              !token &&
              !!baseUrl &&
              !!cdnBaseUrl &&
              (!accountId || normalizedAccountId === 'default');

            if (onlyDefaultPrefill) return null;

            const startedConfig = !!token || !!accountId;
            if (!startedConfig) return null;

            const missing = [
              !token ? (t('wechatToken') as string) : null,
              !baseUrl ? (t('wechatBaseUrl') as string) : null,
              !cdnBaseUrl ? (t('wechatCdnBaseUrl') as string) : null,
              !accountId ? (t('wechatAccountId') as string) : null,
            ].filter((value): value is string => !!value);

            if (missing.length > 0) {
              return (t('imValidationIncompletePlatform') as string)
                .replace('{platform}', t('imWechatTitle') as string)
                .replace('{fields}', missing.join(' / '));
            }

            if (!isHttpUrl(baseUrl)) {
              return (t('imValidationInvalidField') as string)
                .replace('{platform}', t('imWechatTitle') as string)
                .replace('{field}', t('wechatBaseUrl') as string);
            }

            if (!isHttpUrl(cdnBaseUrl)) {
              return (t('imValidationInvalidField') as string)
                .replace('{platform}', t('imWechatTitle') as string)
                .replace('{field}', t('wechatCdnBaseUrl') as string);
            }

            return null;
          })()
        : null) ??
      (selected.has('qq')
        ? validatePlatform(t('imQqTitle') as string, [
            [imForm.qq_app_id, t('qqAppId') as string],
            [imForm.qq_app_secret, t('qqAppSecret') as string],
          ])
        : null) ??
      (selected.has('feishu')
        ? validatePlatform(t('imFeishuTitle') as string, [
            [imForm.feishu_app_id, t('feishuAppId') as string],
            [imForm.feishu_app_secret, t('feishuAppSecret') as string],
          ])
        : null) ??
      (selected.has('telegram')
        ? (validatePlatform(t('imTelegramTitle') as string, [
            [imForm.tg_bot_token, t('tgBotToken') as string],
          ]) ??
          (imForm.tg_bot_token.trim() !== imBaseline.tg_bot_token &&
          !isTelegramToken(imForm.tg_bot_token.trim())
            ? (t('imValidationInvalidField') as string)
                .replace('{platform}', t('imTelegramTitle') as string)
                .replace('{field}', t('tgBotToken') as string)
            : null))
        : null);

    if (message) {
      setError(message);
      pushToast(message, 'error', 5000);
      return;
    }

    const full = imToPatch(imForm);
    await savePatch(full, imBaseline, () => {
      imBaseline = full;
    });
  };

  const saveSearch = async () => {
    const full = searchToPatch(searchForm);
    await savePatch(full, searchBaseline, () => {
      searchBaseline = full;
    });
  };

  const addPlatform = (id: PlatformId) => {
    setSelectedPlatforms((prev) => [...prev, id]);
  };

  const clearPlatform = (id: PlatformId) => {
    setSelectedPlatforms((prev) => prev.filter((item) => item !== id));
    if (id === 'wechat') {
      setImForm('wechat_token', '');
      setImForm('wechat_base_url', WECHAT_DEFAULT_BASE_URL);
      setImForm('wechat_cdn_base_url', WECHAT_DEFAULT_CDN_BASE_URL);
      setImForm('wechat_account_id', '');
    } else if (id === 'feishu') {
      setImForm('feishu_app_id', '');
      setImForm('feishu_app_secret', '');
    } else if (id === 'qq') {
      setImForm('qq_app_id', '');
      setImForm('qq_app_secret', '');
    } else {
      setImForm('tg_bot_token', '');
    }
  };

  const onWechatLoginComplete = (data: WechatLoginStatus) => {
    batch(() => {
      if (data.token) setImForm('wechat_token', data.token);
      setImForm('wechat_base_url', data.base_url?.trim() || WECHAT_DEFAULT_BASE_URL);
      if (data.account_id) setImForm('wechat_account_id', data.account_id);
      if (!imForm.wechat_cdn_base_url.trim()) {
        setImForm('wechat_cdn_base_url', WECHAT_DEFAULT_CDN_BASE_URL);
      }
    });
    setWechatAdvancedOpen(true);
    pushToast(t('imWechatCredsFilled') as string, 'info', 6000);
  };

  const renderPlatformCard = (id: PlatformId) => (
    <div class="rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-white/[0.02] overflow-hidden">
      {/* Card header */}
      <div class="flex items-center justify-between gap-3 page-inset py-3.5 border-b border-[var(--color-border-subtle)] bg-white/[0.015]">
        <h3 class="m-0 text-[0.9rem] font-semibold text-[var(--color-text-primary)]">
          {platformLabel(id)}
        </h3>
        <Button variant="danger-ghost" size="sm" onClick={() => clearPlatform(id)}>
          {t('setupImRemove')}
        </Button>
      </div>

      {/* Card body */}
      <div class="p-5">
        <Show when={id === 'wechat'}>
          <Banner kind="info" message={t('wechatLoginNote') as string} />
          <WechatWizardPanel
            configured={isWechatConfigured()}
            accountId={imForm.wechat_account_id.trim()}
            onConfigured={onWechatLoginComplete}
          />
          {/* Collapsible advanced credentials */}
          <div class="mt-4 rounded-[var(--radius-sm)] border border-[var(--color-border-subtle)] overflow-hidden">
            <button
              type="button"
              class="w-full flex items-center justify-between px-4 py-2.5 text-[0.8rem] font-medium text-[var(--color-text-secondary)] hover:bg-white/[0.04] transition text-left"
              onClick={() => setWechatAdvancedOpen((v) => !v)}
            >
              <span>{t('imAdvancedSettings')}</span>
              <svg
                xmlns="http://www.w3.org/2000/svg"
                viewBox="0 0 24 24"
                fill="none"
                stroke="currentColor"
                stroke-width="2"
                stroke-linecap="round"
                stroke-linejoin="round"
                class={`h-3.5 w-3.5 text-[var(--color-text-muted)] transition-transform duration-150 ${wechatAdvancedOpen() ? 'rotate-180' : ''}`}
                aria-hidden="true"
              >
                <polyline points="6 9 12 15 18 9" />
              </svg>
            </button>
            <Show when={wechatAdvancedOpen()}>
              <div class="border-t border-[var(--color-border-subtle)] px-4 pt-4 pb-5 grid gap-4 sm:grid-cols-2">
                <TextInput
                  type="password"
                  label={t('wechatToken')}
                  value={imForm.wechat_token}
                  onInput={(e) => setImForm('wechat_token', e.currentTarget.value)}
                />
                <TextInput
                  label={t('wechatAccountId')}
                  placeholder={t('wechatAccountIdPlaceholder') as string}
                  value={imForm.wechat_account_id}
                  onInput={(e) => setImForm('wechat_account_id', e.currentTarget.value)}
                />
                <TextInput
                  type="url"
                  label={t('wechatBaseUrl')}
                  placeholder={t('wechatBaseUrlPlaceholder') as string}
                  value={imForm.wechat_base_url}
                  readOnly
                />
                <TextInput
                  type="url"
                  label={t('wechatCdnBaseUrl')}
                  placeholder={t('wechatCdnBaseUrlPlaceholder') as string}
                  value={imForm.wechat_cdn_base_url}
                  readOnly
                />
              </div>
            </Show>
          </div>
        </Show>

        <Show when={id === 'feishu'}>
          <div class="grid gap-4 sm:grid-cols-2">
            <TextInput
              label={t('feishuAppId')}
              value={imForm.feishu_app_id}
              onInput={(event) => setImForm('feishu_app_id', event.currentTarget.value)}
            />
            <TextInput
              type="password"
              label={t('feishuAppSecret')}
              value={imForm.feishu_app_secret}
              onInput={(event) => setImForm('feishu_app_secret', event.currentTarget.value)}
            />
          </div>
        </Show>

        <Show when={id === 'qq'}>
          <div class="grid gap-4 sm:grid-cols-2">
            <TextInput
              label={t('qqAppId')}
              value={imForm.qq_app_id}
              onInput={(event) => setImForm('qq_app_id', event.currentTarget.value)}
            />
            <TextInput
              type="password"
              label={t('qqAppSecret')}
              value={imForm.qq_app_secret}
              onInput={(event) => setImForm('qq_app_secret', event.currentTarget.value)}
            />
          </div>
        </Show>

        <Show when={id === 'telegram'}>
          <div class="grid gap-4 sm:grid-cols-2">
            <TextInput
              type="password"
              label={t('tgBotToken')}
              value={imForm.tg_bot_token}
              onInput={(event) => setImForm('tg_bot_token', event.currentTarget.value)}
            />
          </div>
        </Show>
      </div>
    </div>
  );

  return (
    <div class="setup-shell bg-[radial-gradient(circle_at_top,rgba(232,54,45,0.12),transparent_36%),linear-gradient(180deg,#16161b_0%,#0e1014_100%)]">
      <div class="setup-container max-w-4xl mx-auto px-4 py-8 sm:px-6 sm:py-10">
        <div class="setup-card rounded-[var(--radius-lg)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-card)] shadow-[0_24px_80px_rgba(0,0,0,0.28)]">
          <div class="setup-head px-6 py-6 border-b border-[var(--color-border-subtle)]">
            <div class="flex items-start justify-between gap-4">
              <div>
                <p class="m-0 text-[0.78rem] uppercase tracking-[0.18em] text-[var(--color-accent-soft)]">
                  {t('setupEyebrow')}
                </p>
                <h1 class="m-0 mt-2 text-2xl font-semibold text-[var(--color-text-primary)]">
                  {t('setupTitle')}
                </h1>
                <p class="setup-intro m-0 mt-2 text-[0.92rem] text-[var(--color-text-muted)] max-w-2xl">
                  {t('setupIntro')}
                </p>
              </div>
              <div class="shrink-0">
                <LanguageSwitcher />
              </div>
            </div>
            <div class="setup-steps grid gap-2 sm:grid-cols-4 mt-5">
              <For each={steps()}>
                {(item, index) => (
                  <div
                    class={[
                      'setup-step rounded-[var(--radius-sm)] border px-3 py-3',
                      index() === step()
                        ? 'border-[var(--color-border-accent)] bg-[var(--color-accent)]/10'
                        : index() < step()
                          ? 'border-[rgba(104,211,145,0.22)] bg-[rgba(104,211,145,0.08)]'
                          : 'border-[var(--color-border-subtle)] bg-white/[0.02]',
                    ].join(' ')}
                  >
                    <div class="text-[0.74rem] text-[var(--color-text-muted)]">
                      {(t('setupStepLabel') as string).replace('{index}', String(index() + 1))}
                    </div>
                    <div class="mt-1 text-[0.88rem] font-medium text-[var(--color-text-primary)]">
                      {item.title}
                    </div>
                  </div>
                )}
              </For>
            </div>
          </div>

          <div class="setup-body p-6 sm:p-8">
            <Show when={loading()}>
              <Banner kind="info" message={t('statusLoading') as string} />
            </Show>
            <Show when={!loading() && error()}>
              <div class="mb-4">
                <Banner kind="error" message={error() ?? undefined} />
              </div>
            </Show>
            <Show when={!loading()}>
              <div class="mb-6">
                <h2 class="m-0 text-xl font-semibold text-[var(--color-text-primary)]">
                  {steps()[step()]?.title}
                </h2>
                <p class="m-0 mt-2 text-[0.9rem] text-[var(--color-text-muted)]">
                  {steps()[step()]?.description}
                </p>
              </div>

              <Switch>
                <Match when={step() === 0}>
                  <div class="grid gap-4 sm:grid-cols-2">
                    <div class="sm:col-span-2 flex flex-col gap-2">
                      <div class="text-[0.8rem] text-[var(--color-text-secondary)] font-medium">
                        {t('llmFillDefaults') as string}
                      </div>
                      <div class="flex flex-wrap gap-2">
                        <For each={PRESET_BUTTONS}>
                          {(key) => (
                            <Button
                              size="sm"
                              variant="secondary"
                              active={provider() === key}
                              onClick={() => applyPreset(key)}
                            >
                              {providerLabel(key)}
                            </Button>
                          )}
                        </For>
                      </div>
                    </div>
                    <TextInput
                      label={
                        <>
                          {t('llmModel')}
                          <Show when={providerLinks()}>
                            {(links) => (
                              <LabelLink href={links().docsUrl}>
                                {t('llmProviderDocs') as string} ↗
                              </LabelLink>
                            )}
                          </Show>
                        </>
                      }
                      value={llmForm.llm_model}
                      onInput={(event) => setLlmForm('llm_model', event.currentTarget.value)}
                    />
                    <TextInput
                      type="password"
                      label={
                        <>
                          {t('llmApiKey')}
                          <Show when={providerLinks()}>
                            {(links) => (
                              <LabelLink href={links().consoleUrl}>
                                {t('llmProviderConsole') as string} ↗
                              </LabelLink>
                            )}
                          </Show>
                        </>
                      }
                      value={llmForm.llm_api_key}
                      onInput={(event) => setLlmForm('llm_api_key', event.currentTarget.value)}
                    />

                    <Show when={provider() === 'openai'}>
                      <TextInput
                        label={t('llmReasoningEffort')}
                        placeholder={t('llmReasoningEffortPlaceholder') as string}
                        value={llmForm.llm_reasoning_effort}
                        onInput={(event) =>
                          setLlmForm('llm_reasoning_effort', event.currentTarget.value)
                        }
                      />
                    </Show>

                    <Show when={isAdvancedProvider(provider())}>
                      <>
                        <TextInput
                          label={t('llmBackend')}
                          placeholder={t('llmBackendPlaceholder') as string}
                          value={llmForm.llm_backend_type}
                          onInput={(event) =>
                            setLlmForm('llm_backend_type', event.currentTarget.value)
                          }
                        />
                        <TextInput
                          type="url"
                          label={t('llmBaseUrl')}
                          placeholder={t('llmBaseUrlPlaceholder') as string}
                          value={llmForm.llm_base_url}
                          onInput={(event) => setLlmForm('llm_base_url', event.currentTarget.value)}
                        />
                        <TextInput
                          label={t('llmMaxTokensField')}
                          placeholder={t('llmMaxTokensFieldPlaceholder') as string}
                          value={llmForm.llm_max_tokens_field}
                          onInput={(event) =>
                            setLlmForm('llm_max_tokens_field', event.currentTarget.value)
                          }
                        />
                      </>
                    </Show>
                  </div>
                </Match>

                <Match when={step() === 1}>
                  <div class="flex flex-col gap-5">
                    {/* Platform picker — always visible */}
                    <div class="rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-white/[0.02] px-4 py-3">
                      <div class="flex flex-wrap items-center gap-3 min-h-[2rem]">
                        <p class="m-0 text-[0.82rem] text-[var(--color-text-muted)] flex-1 min-w-[12rem]">
                          {t('setupImPickerHint')}
                        </p>
                        <Show
                          when={remainingPlatforms().length > 0}
                          fallback={
                            <span class="text-[0.8rem] text-[var(--color-text-muted)] italic">
                              {t('setupImAdded')}
                            </span>
                          }
                        >
                          <div class="flex flex-wrap gap-2">
                            <For each={remainingPlatforms()}>
                              {(id) => (
                                <Button
                                  size="sm"
                                  variant="secondary"
                                  onClick={() => addPlatform(id)}
                                >
                                  + {platformLabel(id)}
                                </Button>
                              )}
                            </For>
                          </div>
                        </Show>
                      </div>
                    </div>

                    {/* Empty state */}
                    <Show when={selectedPlatforms().length === 0}>
                      <div class="rounded-[var(--radius-lg)] border border-dashed border-[var(--color-border-subtle)] bg-white/[0.02] px-6 py-10 flex flex-col items-center justify-center text-center">
                        <p class="m-0 text-[var(--color-text-primary)] font-medium">
                          {t('setupImEmpty')}
                        </p>
                        <p class="m-0 mt-2 text-[0.86rem] text-[var(--color-text-muted)]">
                          {t('setupImPickerHint')}
                        </p>
                      </div>
                    </Show>

                    {/* Platform cards */}
                    <For each={selectedPlatforms()}>{(id) => renderPlatformCard(id)}</For>
                  </div>
                </Match>

                <Match when={step() === 2}>
                  <div class="grid gap-4 sm:grid-cols-2">
                    <SearchFields
                      form={searchForm}
                      onChange={(field, value) => setSearchForm(field, value)}
                    />
                    <TextInput
                      label={t('webreqHttpAllowlist')}
                      placeholder={t('webreqHttpAllowlistPlaceholder') as string}
                      value={searchForm.search_http_allowlist}
                      onInput={(event) =>
                        setSearchForm('search_http_allowlist', event.currentTarget.value)
                      }
                    />
                  </div>
                </Match>

                <Match when={step() === 3}>
                  <div class="space-y-4">
                    <Banner
                      kind="success"
                      message={
                        appStatus()?.runtime_ready
                          ? (t('setupRestartBanner') as string)
                          : (t('configRestartRequired') as string)
                      }
                    />
                  </div>
                </Match>
              </Switch>
            </Show>
          </div>

          <div class="setup-actions px-6 py-5 border-t border-[var(--color-border-subtle)] flex flex-wrap items-center justify-between gap-3">
            <div>
              <Show when={step() > 0 && step() < 3}>
                <Button variant="ghost" onClick={prev} disabled={saving()}>
                  {t('setupBack')}
                </Button>
              </Show>
            </div>
            <div class="flex flex-wrap items-center justify-end gap-2">
              <Show when={step() < 3}>
                <span class="text-[0.82rem] text-[var(--color-text-muted)]">
                  {t('setupSkipHint')}
                </span>
              </Show>
              <Show when={step() < 3}>
                <Button variant="secondary" onClick={next} disabled={saving()}>
                  {t('setupSkip')}
                </Button>
              </Show>
              <Show when={step() === 0}>
                <Button variant="primary" onClick={() => void saveLlm()} disabled={saving()}>
                  {t('setupSaveAndNext')}
                </Button>
              </Show>
              <Show when={step() === 1}>
                <Button variant="primary" onClick={() => void saveIm()} disabled={saving()}>
                  {t('setupSaveAndNext')}
                </Button>
              </Show>
              <Show when={step() === 2}>
                <Button variant="primary" onClick={() => void saveSearch()} disabled={saving()}>
                  {t('setupFinish')}
                </Button>
              </Show>
              <Show when={step() === 3}>
                <Button
                  variant="primary"
                  onClick={() => {
                    if (appStatus()?.runtime_ready) window.location.hash = '#webim';
                    else props.onRestartRequest('webim');
                  }}
                >
                  {appStatus()?.runtime_ready ? t('setupRestartNow') : t('sysInfoRestart')}
                </Button>
              </Show>
            </div>
          </div>
        </div>
      </div>
    </div>
  );
};
