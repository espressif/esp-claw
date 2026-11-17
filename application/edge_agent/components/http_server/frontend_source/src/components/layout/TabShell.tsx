import type { Component, JSX } from 'solid-js';

type TabShellProps = {
  children: JSX.Element;
  class?: string;
};

export const TabShell: Component<TabShellProps> = (props) => {
  return (
    <section class={['page-surface', props.class ?? ''].filter(Boolean).join(' ')}>
      {props.children}
    </section>
  );
};
