import type { AppConfig } from '../api/client';
import { t } from '../i18n';

export type PresetKey =
  | 'trial'
  | 'openai'
  | 'bailian'
  | 'deepseek'
  | 'anthropic'
  | 'kimi_global'
  | 'kimi_cn'
  | 'minimax_global'
  | 'minimax_cn'
  | 'anthropic_compatible'
  | 'openai_compatible';

type ProviderPreset = {
  llm_backend_type: string;
  llm_base_url: string;
  llm_auth_type: string;
  llm_max_tokens_field: string;
  llm_reasoning_effort?: string;
  llm_default_image_max_bytes: string;
  llm_supports_vision: boolean;
  llm_image_remote_url_only: boolean;
  llm_model: string;
  advanced: boolean;
};

const PROVIDER_PRESETS: Record<PresetKey, ProviderPreset> = {
  trial: {
    llm_backend_type: 'openai_compatible',
    llm_base_url: '',
    llm_auth_type: '',
    llm_max_tokens_field: 'max_tokens',
    llm_default_image_max_bytes: '524288',
    llm_supports_vision: true,
    llm_image_remote_url_only: false,
    llm_model: 'device-chat',
    advanced: false,
  },
  openai: {
    llm_backend_type: 'openai_responses',
    llm_base_url: 'https://api.openai.com/v1',
    llm_auth_type: 'bearer',
    llm_max_tokens_field: 'max_output_tokens',
    llm_reasoning_effort: 'medium',
    llm_default_image_max_bytes: '524288',
    llm_supports_vision: true,
    llm_image_remote_url_only: false,
    llm_model: 'gpt-5.6-sol',
    advanced: false,
  },
  bailian: {
    llm_backend_type: 'openai_compatible',
    llm_base_url: 'https://dashscope.aliyuncs.com/compatible-mode/v1',
    llm_auth_type: 'bearer',
    llm_max_tokens_field: 'max_tokens',
    llm_default_image_max_bytes: '524288',
    llm_supports_vision: true,
    llm_image_remote_url_only: false,
    llm_model: 'qwen3.6-plus',
    advanced: false,
  },
  deepseek: {
    llm_backend_type: 'openai_compatible',
    llm_base_url: 'https://api.deepseek.com',
    llm_auth_type: 'bearer',
    llm_max_tokens_field: 'max_completion_tokens',
    llm_default_image_max_bytes: '524288',
    llm_supports_vision: true,
    llm_image_remote_url_only: false,
    llm_model: 'deepseek-v4-flash',
    advanced: false,
  },
  anthropic: {
    llm_backend_type: 'anthropic_compatible',
    llm_base_url: 'https://api.anthropic.com/v1',
    llm_auth_type: 'api-key',
    llm_max_tokens_field: 'max_tokens',
    llm_default_image_max_bytes: '524288',
    llm_supports_vision: true,
    llm_image_remote_url_only: false,
    llm_model: 'claude-sonnet-4-6',
    advanced: false,
  },
  kimi_global: {
    llm_backend_type: 'openai_compatible',
    llm_base_url: 'https://api.moonshot.ai/v1',
    llm_auth_type: 'bearer',
    llm_max_tokens_field: 'max_completion_tokens',
    llm_default_image_max_bytes: '524288',
    llm_supports_vision: true,
    llm_image_remote_url_only: false,
    llm_model: 'kimi-k2.6',
    advanced: false,
  },
  kimi_cn: {
    llm_backend_type: 'openai_compatible',
    llm_base_url: 'https://api.moonshot.cn/v1',
    llm_auth_type: 'bearer',
    llm_max_tokens_field: 'max_completion_tokens',
    llm_default_image_max_bytes: '524288',
    llm_supports_vision: true,
    llm_image_remote_url_only: false,
    llm_model: 'kimi-k2.6',
    advanced: false,
  },
  minimax_global: {
    llm_backend_type: 'anthropic_compatible',
    llm_base_url: 'https://api.minimax.io/anthropic/v1',
    llm_auth_type: 'api-key',
    llm_max_tokens_field: 'max_tokens',
    llm_default_image_max_bytes: '524288',
    llm_supports_vision: true,
    llm_image_remote_url_only: false,
    llm_model: 'MiniMax-M3',
    advanced: false,
  },
  minimax_cn: {
    llm_backend_type: 'anthropic_compatible',
    llm_base_url: 'https://api.minimaxi.com/anthropic/v1',
    llm_auth_type: 'api-key',
    llm_max_tokens_field: 'max_tokens',
    llm_default_image_max_bytes: '524288',
    llm_supports_vision: true,
    llm_image_remote_url_only: false,
    llm_model: 'MiniMax-M3',
    advanced: false,
  },
  openai_compatible: {
    llm_backend_type: 'openai_compatible',
    llm_base_url: 'https://api.openai.com/v1',
    llm_auth_type: 'bearer',
    llm_max_tokens_field: 'max_completion_tokens',
    llm_default_image_max_bytes: '524288',
    llm_supports_vision: true,
    llm_image_remote_url_only: false,
    llm_model: 'gpt-5.4',
    advanced: true,
  },
  anthropic_compatible: {
    llm_backend_type: 'anthropic_compatible',
    llm_base_url: 'https://api.anthropic.com/v1',
    llm_auth_type: 'api-key',
    llm_max_tokens_field: 'max_tokens',
    llm_default_image_max_bytes: '524288',
    llm_supports_vision: true,
    llm_image_remote_url_only: false,
    llm_model: 'claude-sonnet-4-6',
    advanced: true,
  },
};

const PRESET_BUTTONS: PresetKey[] = [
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

export type LlmForm = {
  llm_endpoint_provider: string;
  llm_api_key: string;
  llm_model: string;
  llm_timeout_ms: string;
  llm_max_tokens: string;
  llm_backend_type: string;
  llm_base_url: string;
  llm_auth_type: string;
  llm_default_image_max_bytes: string;
  llm_max_tokens_field: string;
  llm_reasoning_effort: string;
  llm_supports_vision: boolean;
  llm_image_remote_url_only: boolean;
};

function parseBool(value: string | undefined): boolean {
  return value === 'true' || value === '1';
}

export function presetLabel(key: PresetKey): string {
  switch (key) {
    case 'trial':
      return t('llmProviderTrial') as string;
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

export const llmFromConfig = (config: Partial<AppConfig>): LlmForm => ({
  llm_endpoint_provider: config.llm_endpoint_provider ?? '',
  llm_api_key: config.llm_api_key ?? '',
  llm_model: config.llm_model ?? '',
  llm_timeout_ms: config.llm_timeout_ms ?? '',
  llm_max_tokens: config.llm_max_tokens ?? '',
  llm_backend_type: config.llm_backend_type ?? '',
  llm_base_url: config.llm_base_url ?? '',
  llm_auth_type: config.llm_auth_type ?? '',
  llm_default_image_max_bytes: config.llm_default_image_max_bytes ?? '',
  llm_max_tokens_field: config.llm_max_tokens_field ?? '',
  llm_reasoning_effort: config.llm_reasoning_effort ?? 'medium',
  llm_supports_vision: parseBool(config.llm_supports_vision),
  llm_image_remote_url_only: parseBool(config.llm_image_remote_url_only),
});

export const llmToPatch = (form: LlmForm): Partial<AppConfig> => ({
  ...(form.llm_endpoint_provider ? { llm_endpoint_provider: form.llm_endpoint_provider } : {}),
  llm_api_key: form.llm_api_key.trim(),
  llm_model: form.llm_model.trim(),
  llm_timeout_ms: form.llm_timeout_ms.trim(),
  llm_max_tokens: form.llm_max_tokens.trim(),
  llm_backend_type: form.llm_backend_type.trim(),
  llm_base_url: form.llm_base_url.trim(),
  llm_auth_type: form.llm_auth_type.trim(),
  llm_default_image_max_bytes: form.llm_default_image_max_bytes.trim(),
  llm_max_tokens_field: form.llm_max_tokens_field.trim(),
  llm_reasoning_effort: form.llm_reasoning_effort.trim(),
  llm_supports_vision: String(form.llm_supports_vision),
  llm_image_remote_url_only: String(form.llm_image_remote_url_only),
});

// Only firmware with a device credential provider exposes this field.
export function presetButtons(form: LlmForm): PresetKey[] {
  return form.llm_endpoint_provider ? ['trial', ...PRESET_BUTTONS] : PRESET_BUTTONS;
}

export function presetFields(key: PresetKey, form: LlmForm): Partial<LlmForm> {
  const { advanced, ...fields } = PROVIDER_PRESETS[key];
  return {
    ...fields,
    llm_reasoning_effort: fields.llm_reasoning_effort ?? 'medium',
    llm_endpoint_provider: form.llm_endpoint_provider ? (key === 'trial' ? 'trial' : 'static') : '',
    ...(key === 'trial' ? { llm_api_key: '' } : {}),
  };
}

export function isAdvancedProvider(key: PresetKey): boolean {
  return PROVIDER_PRESETS[key].advanced;
}
