import type { AppConfig } from '../api/client';
import { ModelField } from '../components/system/ModelField';
import { ConfigApplyStatus } from '../components/ui/ConfigApplyStatus';
import { createEffect, createMemo, createSignal, Show, type Component } from 'solid-js';
import { t } from '../i18n';
import {
  isAdvancedProvider,
  llmFromConfig,
  llmToPatch,
  presetButtons,
  presetFields,
  presetLabel,
  type LlmForm,
  type PresetKey,
} from '../constants/llmPresets';
import { createConfigTab } from '../state/configTab';
import { TabShell } from '../components/layout/TabShell';
import { PageHeader } from '../components/ui/PageHeader';
import { CollapsibleConfigBlock, StaticConfigBlock } from '../components/ui/ConfigBlocks';
import { TextInput } from '../components/ui/FormField';
import { SavePanel } from '../components/ui/SavePanel';
import { Banner } from '../components/ui/Banner';
import { Switch } from '../components/ui/Switch';
import { Button } from '../components/ui/Button';
import { LabelLink } from '../components/ui/LabelLink';
import { getProviderLinks } from '../constants/externalLinks';
import { pushToast } from '../state/toast';

type ImageGenForm = {
  image_gen_backend_type: string;
  image_gen_api_key: string;
  image_gen_model: string;
  image_gen_base_url: string;
  image_gen_auth_type: string;
  image_gen_timeout_ms: string;
};

type LlmPageForm = LlmForm & ImageGenForm;

function llmPageFromConfig(config: Partial<AppConfig>): LlmPageForm {
  return {
    ...llmFromConfig(config),
    image_gen_backend_type: config.image_gen_backend_type ?? '',
    image_gen_api_key: config.image_gen_api_key ?? '',
    image_gen_model: config.image_gen_model ?? '',
    image_gen_base_url: config.image_gen_base_url ?? '',
    image_gen_auth_type: config.image_gen_auth_type ?? '',
    image_gen_timeout_ms: config.image_gen_timeout_ms ?? '120000',
  };
}

function llmPageToPatch(form: LlmPageForm): Partial<AppConfig> {
  return {
    ...llmToPatch(form),
    image_gen_backend_type: form.image_gen_backend_type.trim(),
    image_gen_api_key: form.image_gen_api_key.trim(),
    image_gen_model: form.image_gen_model.trim(),
    image_gen_base_url: form.image_gen_base_url.trim(),
    image_gen_auth_type: form.image_gen_auth_type.trim(),
    image_gen_timeout_ms: form.image_gen_timeout_ms.trim(),
  };
}

function isPositiveInteger(value: string): boolean {
  return /^[1-9]\d*$/.test(value);
}

function effectiveImageGenAuth(backend: string, auth: string): string {
  const trimmed = auth.trim();
  if (trimmed) return trimmed;
  const kind = backend.trim();
  if (kind === 'gemini') return 'api-key';
  if (kind === 'openai_images' || kind === 'dashscope') return 'bearer';
  return '';
}

export const LlmPage: Component = () => {
  const tab = createConfigTab<LlmPageForm>({
    tab: 'llm',
    groups: ['llm'],
    toForm: llmPageFromConfig,
    fromForm: llmPageToPatch,
  });
  const [validationError, setValidationError] = createSignal<string | null>(null);
  const [advancedOpen, setAdvancedOpen] = createSignal(false);
  const [imageGenOpen, setImageGenOpen] = createSignal(false);
  const [selectedPreset, setSelectedPreset] = createSignal<PresetKey | null>(null);
  const trial = () => tab.form.llm_endpoint_provider === 'trial';
  const providerLinks = createMemo(() => {
    const key = selectedPreset();
    return key ? getProviderLinks(key) : undefined;
  });

  createEffect(
    () => [
      tab.form.llm_endpoint_provider,
      tab.form.llm_api_key,
      tab.form.llm_model,
      tab.form.llm_max_tokens,
      tab.form.llm_backend_type,
      tab.form.llm_base_url,
      tab.form.llm_auth_type,
      tab.form.llm_default_image_max_bytes,
      tab.form.llm_max_tokens_field,
      tab.form.llm_reasoning_effort,
      tab.form.llm_supports_vision,
      tab.form.llm_image_remote_url_only,
      tab.form.image_gen_backend_type,
      tab.form.image_gen_api_key,
      tab.form.image_gen_model,
      tab.form.image_gen_base_url,
      tab.form.image_gen_auth_type,
      tab.form.image_gen_timeout_ms,
    ],
    () => {
      setValidationError(null);
    },
  );

  const applyPreset = (key: PresetKey) => {
    tab.setForm((draft) => {
      Object.assign(draft, presetFields(key, draft));
    });
    setSelectedPreset(key);
    setAdvancedOpen(isAdvancedProvider(key));
  };

  const applyImageGenOpenaiPreset = () => {
    tab.setForm((draft) => {
      Object.assign(draft, {
        image_gen_backend_type: 'openai_images',
        image_gen_base_url: 'https://api.openai.com/v1',
        image_gen_auth_type: 'bearer',
        image_gen_model: 'gpt-image-1',
        image_gen_timeout_ms: draft.image_gen_timeout_ms.trim() || '120000',
      });
    });
  };

  const applyImageGenGeminiPreset = () => {
    tab.setForm((draft) => {
      Object.assign(draft, {
        image_gen_backend_type: 'gemini',
        image_gen_base_url: 'https://generativelanguage.googleapis.com/v1beta',
        image_gen_auth_type: 'api-key',
        image_gen_model: 'gemini-2.5-flash-image',
        image_gen_timeout_ms: draft.image_gen_timeout_ms.trim() || '120000',
      });
    });
  };

  const applyImageGenDashscopePreset = () => {
    tab.setForm((draft) => {
      Object.assign(draft, {
        image_gen_backend_type: 'dashscope',
        image_gen_base_url: 'https://dashscope.aliyuncs.com/api/v1',
        image_gen_auth_type: 'bearer',
        image_gen_model: 'wan2.6-t2i',
        image_gen_timeout_ms: draft.image_gen_timeout_ms.trim() || '120000',
      });
    });
  };

  const clearImageGen = () => {
    tab.setForm((draft) => { Object.assign(draft, {
      image_gen_backend_type: '',
      image_gen_api_key: '',
      image_gen_model: '',
      image_gen_base_url: '',
      image_gen_auth_type: '',
      image_gen_timeout_ms: '120000',
    }); });
  };

  const handleSave = async () => {
    const requiredFields: Array<[keyof LlmForm, string]> = [
      ['llm_model', t('llmModel') as string],
      ['llm_max_tokens', t('llmMaxTokens') as string],
      ['llm_backend_type', t('llmBackend') as string],
      ['llm_default_image_max_bytes', t('llmDefaultImageMaxBytes') as string],
      ['llm_max_tokens_field', t('llmMaxTokensField') as string],
      ['llm_reasoning_effort', t('llmReasoningEffort') as string],
    ];
    if (!trial()) requiredFields.push(['llm_base_url', t('llmBaseUrl') as string]);
    if (!trial() && tab.form.llm_auth_type !== 'none') {
      requiredFields.push(['llm_api_key', t('llmApiKey') as string]);
    }
    const missing = requiredFields
      .filter(([key]) => typeof tab.form[key] === 'string' && !(tab.form[key] as string).trim())
      .map(([, label]) => label);

    if (missing.length > 0) {
      const message = (t('llmValidationRequiredFields') as string).replace(
        '{fields}',
        missing.join(' / '),
      );
      setValidationError(message);
      pushToast(message, 'error', 5000);
      return;
    }

    if (!isPositiveInteger(tab.form.llm_max_tokens.trim())) {
      const message = t('llmValidationMaxTokens') as string;
      setValidationError(message);
      pushToast(message, 'error', 5000);
      return;
    }

    if (!isPositiveInteger(tab.form.llm_default_image_max_bytes.trim())) {
      const message = t('llmValidationImageMaxBytes') as string;
      setValidationError(message);
      pushToast(message, 'error', 5000);
      return;
    }

    const imageGenConfigured = Boolean(
      tab.form.image_gen_backend_type.trim() ||
        tab.form.image_gen_api_key.trim() ||
        tab.form.image_gen_model.trim() ||
        tab.form.image_gen_base_url.trim(),
    );
    if (imageGenConfigured) {
      const imgRequired: Array<[keyof ImageGenForm, string]> = [
        ['image_gen_backend_type', t('imageGenBackend') as string],
        ['image_gen_model', t('imageGenModel') as string],
        ['image_gen_base_url', t('imageGenBaseUrl') as string],
      ];
      if (tab.form.image_gen_auth_type.trim() !== 'none') {
        imgRequired.push(['image_gen_api_key', t('imageGenApiKey') as string]);
      }
      const imgMissing = imgRequired
        .filter(([key]) => !tab.form[key].trim())
        .map(([, label]) => label);
      if (imgMissing.length > 0) {
        const message = (t('imageGenValidationRequiredFields') as string).replace(
          '{fields}',
          imgMissing.join(' / '),
        );
        setValidationError(message);
        pushToast(message, 'error', 5000);
        return;
      }
      if (!isPositiveInteger(tab.form.image_gen_timeout_ms.trim())) {
        const message = t('imageGenValidationTimeout') as string;
        setValidationError(message);
        pushToast(message, 'error', 5000);
        return;
      }
    }

    await tab.save();
  };

  return (
    <TabShell>
      <PageHeader title={t('navLlm') as string} description={t('sectionLlm') as string} />
      <Show when={tab.loading()}>
        <div class="page-inset pt-4">
          <Banner kind="info" message={t('statusLoading') as string} />
        </div>
      </Show>
      <Show when={validationError() ?? tab.error()}>
        <div class="page-inset pt-4">
          <Banner kind="error" message={validationError() ?? tab.error() ?? undefined} />
        </div>
      </Show>
      {/* Wait for the loaded baseline before accepting edits. */}
      <fieldset
        class="min-w-0 border-0 p-0 m-0 mt-2 divide-y divide-[var(--color-border-subtle)]"
        disabled={tab.loading()}
        aria-busy={tab.loading() ? 'true' : 'false'}
      >
        <StaticConfigBlock title={t('sectionLlm') as string}>
          <div class="flex flex-col gap-3 pt-2">
            <div class="flex flex-col gap-2">
              <div class="text-[0.8rem] text-[var(--color-text-secondary)] font-medium">
                {t('llmFillDefaults') as string}
              </div>
              <div class="flex flex-wrap gap-2">
                {presetButtons(tab.form).map((key) => (
                  <Button
                    size="sm"
                    variant="secondary"
                    active={trial() ? key === 'trial' : key !== 'trial' && selectedPreset() === key}
                    onClick={() => applyPreset(key)}
                  >
                    {presetLabel(key)}
                  </Button>
                ))}
              </div>
            </div>
            <div class="grid gap-3 sm:grid-cols-2">
              <Show when={!trial()} fallback={<Banner kind="info" message={t('llmTrialInfo')} />}>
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
                  value={tab.form.llm_api_key}
                  onInput={(event) => tab.setForm((draft) => { draft.llm_api_key = event.currentTarget.value; })}
                />
                <ModelField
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
                  value={tab.form.llm_model}
                  onChange={(value) => tab.setForm((draft) => { draft.llm_model = value; })}
                  baseUrl={tab.form.llm_base_url}
                  backendType={tab.form.llm_backend_type}
                  authType={tab.form.llm_auth_type}
                  apiKey={tab.form.llm_api_key}
                />
              </Show>
              <TextInput
                label={t('llmMaxTokens')}
                placeholder={t('llmMaxTokensPlaceholder') as string}
                value={tab.form.llm_max_tokens}
                onInput={(event) => tab.setForm((draft) => { draft.llm_max_tokens = event.currentTarget.value; })}
              />
            </div>
          </div>
        </StaticConfigBlock>
        <CollapsibleConfigBlock
          title={t('llmAdvanced') as string}
          defaultOpen={false}
          open={advancedOpen()}
          onOpenChange={setAdvancedOpen}
        >
          <div class="grid gap-3 sm:grid-cols-2 pt-2">
            <Show when={!trial()}>
              <TextInput
                label={t('llmBackend')}
                placeholder={t('llmBackendPlaceholder') as string}
                value={tab.form.llm_backend_type}
                onInput={(event) => tab.setForm((draft) => { draft.llm_backend_type = event.currentTarget.value; })}
              />
              <TextInput
                type="url"
                label={t('llmBaseUrl')}
                placeholder={t('llmBaseUrlPlaceholder') as string}
                value={tab.form.llm_base_url}
                onInput={(event) => tab.setForm((draft) => { draft.llm_base_url = event.currentTarget.value; })}
              />
              <TextInput
                label={t('llmAuthType')}
                placeholder={t('llmAuthTypePlaceholder') as string}
                value={tab.form.llm_auth_type}
                onInput={(event) => tab.setForm((draft) => { draft.llm_auth_type = event.currentTarget.value; })}
              />
              <TextInput
                label={t('llmMaxTokensField')}
                placeholder={t('llmMaxTokensFieldPlaceholder') as string}
                value={tab.form.llm_max_tokens_field}
                onInput={(event) => tab.setForm((draft) => { draft.llm_max_tokens_field = event.currentTarget.value; })}
              />
            </Show>
            <TextInput
              label={t('llmDefaultImageMaxBytes')}
              placeholder={t('llmDefaultImageMaxBytesPlaceholder') as string}
              value={tab.form.llm_default_image_max_bytes}
              onInput={(event) =>
                tab.setForm((draft) => { draft.llm_default_image_max_bytes = event.currentTarget.value; })
              }
            />
            <TextInput
              label={t('llmReasoningEffort')}
              placeholder={t('llmReasoningEffortPlaceholder') as string}
              value={tab.form.llm_reasoning_effort}
              onInput={(event) => tab.setForm((draft) => { draft.llm_reasoning_effort = event.currentTarget.value; })}
            />
            <TextInput
              label={t('llmTimeout')}
              placeholder={t('llmTimeoutPlaceholder') as string}
              value={tab.form.llm_timeout_ms}
              onInput={(event) => tab.setForm((draft) => { draft.llm_timeout_ms = event.currentTarget.value; })}
            />
            <div class="flex items-start">
              <Switch
                checked={tab.form.llm_supports_vision}
                onChange={(checked) => tab.setForm((draft) => { draft.llm_supports_vision = checked; })}
                label={t('llmSupportsVision') as string}
              />
            </div>
            <div class="flex items-start">
              <Switch
                checked={tab.form.llm_image_remote_url_only}
                onChange={(checked) => tab.setForm((draft) => { draft.llm_image_remote_url_only = checked; })}
                label={t('llmImageRemoteUrlOnly') as string}
              />
            </div>
          </div>
        </CollapsibleConfigBlock>
        <CollapsibleConfigBlock
          title={t('sectionImageGen') as string}
          defaultOpen={false}
          open={imageGenOpen()}
          onOpenChange={setImageGenOpen}
        >
          <div class="flex flex-col gap-3 pt-2">
            <p class="text-[0.78rem] text-[var(--color-text-muted)] m-0">
              {t('imageGenNote') as string}
            </p>
            <div class="flex flex-wrap gap-2">
              <Button size="sm" variant="secondary" onClick={applyImageGenOpenaiPreset}>
                {t('imageGenPresetOpenai') as string}
              </Button>
              <Button size="sm" variant="secondary" onClick={applyImageGenGeminiPreset}>
                {t('imageGenPresetGemini') as string}
              </Button>
              <Button size="sm" variant="secondary" onClick={applyImageGenDashscopePreset}>
                {t('imageGenPresetDashscope') as string}
              </Button>
              <Button size="sm" variant="secondary" onClick={clearImageGen}>
                {t('imageGenClear') as string}
              </Button>
            </div>
            <div class="grid gap-3 sm:grid-cols-2">
              <TextInput
                type="password"
                label={t('imageGenApiKey')}
                value={tab.form.image_gen_api_key}
                onInput={(event) => tab.setForm((draft) => { draft.image_gen_api_key = event.currentTarget.value; })}
              />
              <ModelField
                label={t('imageGenModel')}
                placeholder={t('imageGenModelPlaceholder') as string}
                readyMessage={t('imageGenModelsReady') as string}
                value={tab.form.image_gen_model}
                onChange={(value) => tab.setForm((draft) => { draft.image_gen_model = value; })}
                baseUrl={tab.form.image_gen_base_url}
                backendType={tab.form.image_gen_backend_type}
                authType={effectiveImageGenAuth(
                  tab.form.image_gen_backend_type,
                  tab.form.image_gen_auth_type,
                )}
                apiKey={tab.form.image_gen_api_key}
              />
              <TextInput
                label={t('imageGenBackend')}
                placeholder={t('imageGenBackendPlaceholder') as string}
                value={tab.form.image_gen_backend_type}
                onInput={(event) =>
                  tab.setForm((draft) => { draft.image_gen_backend_type = event.currentTarget.value; })
                }
              />
              <TextInput
                type="url"
                label={t('imageGenBaseUrl')}
                placeholder={t('imageGenBaseUrlPlaceholder') as string}
                value={tab.form.image_gen_base_url}
                onInput={(event) => tab.setForm((draft) => { draft.image_gen_base_url = event.currentTarget.value; })}
              />
              <TextInput
                label={t('imageGenAuthType')}
                placeholder={t('imageGenAuthTypePlaceholder') as string}
                value={tab.form.image_gen_auth_type}
                onInput={(event) => tab.setForm((draft) => { draft.image_gen_auth_type = event.currentTarget.value; })}
              />
              <TextInput
                label={t('imageGenTimeout')}
                placeholder={t('imageGenTimeoutPlaceholder') as string}
                value={tab.form.image_gen_timeout_ms}
                onInput={(event) => tab.setForm((draft) => { draft.image_gen_timeout_ms = event.currentTarget.value; })}
              />
            </div>
          </div>
        </CollapsibleConfigBlock>
      </fieldset>
      <SavePanel
        dirty={tab.dirty()}
        saving={tab.saving()}
        onSave={() => handleSave().catch(() => undefined)}
        onDiscard={tab.discard}
        note={t('configAutoApply') as string}
      />
      <ConfigApplyStatus groups={['llm']} />
      <Show when={tab.error()}>
        <div class="page-inset pb-4">
          <Button variant="secondary" onClick={() => void tab.reload()}>
            {t('configReloadDraft')}
          </Button>
        </div>
      </Show>
    </TabShell>
  );
};
