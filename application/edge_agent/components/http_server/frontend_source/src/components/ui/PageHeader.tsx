import type { Component } from 'solid-js';
import type { JSX } from '@solidjs/web';

type PageHeaderProps = {
  title: string;
  description?: string;
  actions?: JSX.Element;
};

export const PageHeader: Component<PageHeaderProps> = (props) => {
  return (
    <div
      class={['page-header', { 'page-header-title-only': !props.description && !props.actions }]}
    >
      <div class={['page-header-text', { 'page-header-text-title-only': !props.description }]}>
        <h2 class="page-header-title">{props.title}</h2>
        {props.description && <p class="page-header-description">{props.description}</p>}
      </div>
      {props.actions && <div class="page-header-actions">{props.actions}</div>}
    </div>
  );
};
