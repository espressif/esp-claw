import { createContext, useContext, type Accessor, type JSX } from 'solid-js';

export type MobileHeader = { title: JSX.Element; leading?: JSX.Element; actions?: JSX.Element };
export type ShellContextValue = {
  setHeader: (header: MobileHeader | undefined) => void;
  footer: Accessor<HTMLDivElement | undefined>;
};
export const ShellContext = createContext<ShellContextValue>();
export const useShell = () => useContext(ShellContext);
