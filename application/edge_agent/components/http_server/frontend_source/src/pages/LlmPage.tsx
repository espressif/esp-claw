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

function isPositiveInteger(value: string): boolean {
  return /^[1-9]\d*$/.test(value);
}

export const LlmPage: Component = () => {
  const tab = createConfigTab<LlmForm>({
    tab: 'llm',
    groups: ['llm'],
    toForm: llmFromConfig,
    fromForm: llmToPatch,
  });
  const [validationError, setValidationError] = createSignal<string | null>(null);
  const [advancedOpen, setAdvancedOpen] = createSignal(false);
  const [selectedPreset, setSelectedPreset] = createSignal<PresetKey | null>(null);
  const trial = () => tab.form.llm_endpoint_provider === 'trial';
  const providerLinks = createMemo(() => {
    const key = selectedPreset();
    return key ? getProviderLinks(key) : undefined;
  });

  createEffect(() => {
    void tab.form.llm_endpoint_provider;
    void tab.form.llm_api_key;
    void tab.form.llm_model;
    void tab.form.llm_max_tokens;
    void tab.form.llm_backend_type;
    void tab.form.llm_base_url;
    void tab.form.llm_auth_type;
    void tab.form.llm_default_image_max_bytes;
    void tab.form.llm_max_tokens_field;
    void tab.form.llm_reasoning_effort;
    void tab.form.llm_supports_vision;
    void tab.form.llm_image_remote_url_only;
    setValidationError(null);
  });

  const applyPreset = (key: PresetKey) => {
    tab.setForm(presetFields(key, tab.form));
    setSelectedPreset(key);
    setAdvancedOpen(isAdvancedProvider(key));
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
        aria-busy={tab.loading()}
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
                  onInput={(event) => tab.setForm('llm_api_key', event.currentTarget.value)}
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
                  onChange={(value) => tab.setForm('llm_model', value)}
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
                onInput={(event) => tab.setForm('llm_max_tokens', event.currentTarget.value)}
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
                onInput={(event) => tab.setForm('llm_backend_type', event.currentTarget.value)}
              />
              <TextInput
                type="url"
                label={t('llmBaseUrl')}
                placeholder={t('llmBaseUrlPlaceholder') as string}
                value={tab.form.llm_base_url}
                onInput={(event) => tab.setForm('llm_base_url', event.currentTarget.value)}
              />
              <TextInput
                label={t('llmAuthType')}
                placeholder={t('llmAuthTypePlaceholder') as string}
                value={tab.form.llm_auth_type}
                onInput={(event) => tab.setForm('llm_auth_type', event.currentTarget.value)}
              />
              <TextInput
                label={t('llmMaxTokensField')}
                placeholder={t('llmMaxTokensFieldPlaceholder') as string}
                value={tab.form.llm_max_tokens_field}
                onInput={(event) => tab.setForm('llm_max_tokens_field', event.currentTarget.value)}
              />
            </Show>
            <TextInput
              label={t('llmDefaultImageMaxBytes')}
              placeholder={t('llmDefaultImageMaxBytesPlaceholder') as string}
              value={tab.form.llm_default_image_max_bytes}
              onInput={(event) =>
                tab.setForm('llm_default_image_max_bytes', event.currentTarget.value)
              }
            />
            <TextInput
              label={t('llmReasoningEffort')}
              placeholder={t('llmReasoningEffortPlaceholder') as string}
              value={tab.form.llm_reasoning_effort}
              onInput={(event) => tab.setForm('llm_reasoning_effort', event.currentTarget.value)}
            />
            <TextInput
              label={t('llmTimeout')}
              placeholder={t('llmTimeoutPlaceholder') as string}
              value={tab.form.llm_timeout_ms}
              onInput={(event) => tab.setForm('llm_timeout_ms', event.currentTarget.value)}
            />
            <div class="flex items-start">
              <Switch
                checked={tab.form.llm_supports_vision}
                onChange={(checked) => tab.setForm('llm_supports_vision', checked)}
                label={t('llmSupportsVision') as string}
              />
            </div>
            <div class="flex items-start">
              <Switch
                checked={tab.form.llm_image_remote_url_only}
                onChange={(checked) => tab.setForm('llm_image_remote_url_only', checked)}
                label={t('llmImageRemoteUrlOnly') as string}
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
