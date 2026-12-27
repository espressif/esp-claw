import { createSignal, For, Show, type Component } from 'solid-js';
import type { ScheduleItem, ScheduleKind } from '../../api/automation';
import { t } from '../../i18n';
import {
  cronValid,
  fromLocalInput,
  INTERVAL_UNITS,
  intervalMs,
  splitInterval,
  toLocalInput,
  type IntervalUnit,
} from '../../state/automation';
import { Button } from '../ui/Button';
import { SelectInput, TextInput } from '../ui/FormField';
import { cronSummary, UNIT_KEYS } from './describe';

const CRON_PRESETS = ['*/5 * * * *', '0 * * * *', '0 9 * * *', '30 18 * * *', '0 9 * * 1', '0 9 1 * *'];

type Props = {
  item: ScheduleItem;
  onChange: (patch: Partial<ScheduleItem>) => void;
};

/** Kind-specific timing inputs shared by the schedule editor and the quick task wizard. */
export const ScheduleTimingFields: Component<Props> = (props) => {
  const [unit, setUnit] = createSignal<IntervalUnit>(splitInterval(props.item.interval_ms).unit);
  const unitMs = () => INTERVAL_UNITS.find((item) => item.id === unit())!.ms;
  const intervalValue = () => (props.item.interval_ms === '' ? '' : String(Number(props.item.interval_ms) / unitMs()));
  const cronOk = () => cronValid(props.item.cron_expr);
  const timeInput = (field: 'start_at_ms' | 'end_at_ms') => ({
    type: 'datetime-local',
    value: toLocalInput(props.item[field]),
    onInput: (event: InputEvent & { currentTarget: HTMLInputElement }) =>
      props.onChange({ [field]: fromLocalInput(event.currentTarget.value) } as Partial<ScheduleItem>),
  });

  return (
    <div class="grid gap-4 sm:grid-cols-2">
      <SelectInput
        label={t('autoKind')}
        value={props.item.kind}
        onChange={(event) => props.onChange({ kind: event.currentTarget.value as ScheduleKind })}
      >
        <option value="cron">{t('autoKindCron')}</option>
        <option value="interval">{t('autoKindInterval')}</option>
        <option value="once">{t('autoKindOnce')}</option>
      </SelectInput>
      <TextInput
        label={t('autoMaxRuns')}
        type="number"
        min="0"
        step="1"
        value={String(props.item.max_runs)}
        hint={t('autoMaxRunsHint')}
        onInput={(event) => props.onChange({ max_runs: Number(event.currentTarget.value || 0) })}
      />
      <Show when={props.item.kind === 'cron'}>
        <TextInput
          full
          label={t('autoCronExpr')}
          value={props.item.cron_expr}
          inputClass="font-mono"
          placeholder="0 9 * * *"
          error={cronOk() ? undefined : t('autoIssueCronInvalid')}
          hint={cronOk() ? `${cronSummary(props.item.cron_expr)} · ${t('autoCronHint')}` : t('autoCronHint')}
          onInput={(event) => props.onChange({ cron_expr: event.currentTarget.value })}
        />
        <div class="flex flex-wrap gap-1.5 sm:col-span-2">
          <For each={CRON_PRESETS}>
            {(preset) => (
              <Button size="xs" variant="secondary" onClick={() => props.onChange({ cron_expr: preset })}>
                {cronSummary(preset)}
              </Button>
            )}
          </For>
        </div>
      </Show>
      <Show when={props.item.kind === 'interval'}>
        <div class="flex items-end gap-2">
          <TextInput
            label={t('autoInterval')}
            type="number"
            min="1"
            fieldClass="flex-1"
            value={intervalValue()}
            onInput={(event) => {
              const raw = event.currentTarget.value;
              props.onChange({ interval_ms: raw === '' ? '' : intervalMs(Number(raw), unit()) });
            }}
          />
          <SelectInput
            fieldClass="w-28"
            value={unit()}
            aria-label={t('autoIntervalUnit') as string}
            onChange={(event) => {
              const next = event.currentTarget.value as IntervalUnit;
              const value = intervalValue();
              setUnit(next);
              if (value !== '') props.onChange({ interval_ms: intervalMs(Number(value), next) });
            }}
          >
            <For each={INTERVAL_UNITS}>{(item) => <option value={item.id}>{t(UNIT_KEYS[item.id])}</option>}</For>
          </SelectInput>
        </div>
        <TextInput label={t('autoFirstRun')} hint={t('autoFirstRunHint')} {...timeInput('start_at_ms')} />
      </Show>
      <Show when={props.item.kind === 'once'}>
        <TextInput label={t('autoRunAt')} {...timeInput('start_at_ms')} />
      </Show>
      <TextInput label={t('autoEndAt')} hint={t('autoEndAtHint')} {...timeInput('end_at_ms')} />
    </div>
  );
};
