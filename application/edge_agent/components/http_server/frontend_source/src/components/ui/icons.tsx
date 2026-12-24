import type { JSX } from '@solidjs/web';
import {
  Activity as ActivityNode,
  ArrowDown as ArrowDownNode,
  ArrowLeft as ArrowLeftNode,
  ArrowUp as ArrowUpNode,
  Blocks as BlocksNode,
  BookOpen as BookOpenNode,
  Bot as BotNode,
  CalendarClock as CalendarClockNode,
  Check as CheckNode,
  ChevronDown as ChevronDownNode,
  ChevronRight as ChevronRightNode,
  CircleAlert as CircleAlertNode,
  CodeXml as CodeXmlNode,
  DatabaseZap as DatabaseZapNode,
  ExternalLink as ExternalLinkNode,
  FileText as FileTextNode,
  Folder as FolderNode,
  HardDriveDownload as HardDriveDownloadNode,
  House as HouseNode,
  ImagePlus as ImagePlusNode,
  Languages as LanguagesNode,
  LoaderCircle as LoaderCircleNode,
  Menu as MenuNode,
  MessageSquare as MessageSquareNode,
  MessageSquareCode as MessageSquareCodeNode,
  MessagesSquare as MessagesSquareNode,
  MoreHorizontal as MoreHorizontalNode,
  PanelLeft as PanelLeftNode,
  Pause as PauseNode,
  Pencil as PencilNode,
  Play as PlayNode,
  Plus as PlusNode,
  RefreshCw as RefreshCwNode,
  Route as RouteNode,
  Search as SearchNode,
  Settings as SettingsNode,
  Square as SquareNode,
  SquarePen as SquarePenNode,
  Trash2 as Trash2Node,
  Upload as UploadNode,
  WandSparkles as WandSparklesNode,
  WifiOff as WifiOffNode,
  WifiPen as WifiPenNode,
  Workflow as WorkflowNode,
  Wrench as WrenchNode,
  X as XNode,
  Zap as ZapNode,
  type IconNode,
} from 'lucide';
import { omit } from 'solid-js';

type IconProps = JSX.SvgSVGAttributes<SVGSVGElement> & { size?: string | number };

function icon(nodes: IconNode) {
  return (props: IconProps) => {
    const svgProps = omit(props, 'size');
    const decorative = () =>
      props['aria-hidden'] === undefined && !props['aria-label'] && !props['aria-labelledby'];
    const children = nodes.map(([tag, attributes]) => {
      const element = document.createElementNS('http://www.w3.org/2000/svg', tag);
      for (const [name, value] of Object.entries(attributes)) {
        if (value !== undefined) element.setAttribute(name, String(value));
      }
      return element;
    });
    return (
      <svg
        xmlns="http://www.w3.org/2000/svg"
        width={props.size ?? 24}
        height={props.size ?? 24}
        viewBox="0 0 24 24"
        fill="none"
        stroke="currentColor"
        stroke-width="2"
        stroke-linecap="round"
        stroke-linejoin="round"
        aria-hidden={decorative() ? 'true' : undefined}
        {...svgProps}
      >
        {children}
      </svg>
    );
  };
}

export const Activity = icon(ActivityNode);
export const ArrowDown = icon(ArrowDownNode);
export const ArrowLeft = icon(ArrowLeftNode);
export const ArrowUp = icon(ArrowUpNode);
export const Blocks = icon(BlocksNode);
export const BookOpen = icon(BookOpenNode);
export const Bot = icon(BotNode);
export const CalendarClock = icon(CalendarClockNode);
export const Check = icon(CheckNode);
export const ChevronDown = icon(ChevronDownNode);
export const ChevronRight = icon(ChevronRightNode);
export const CircleAlert = icon(CircleAlertNode);
export const CodeXml = icon(CodeXmlNode);
export const DatabaseZap = icon(DatabaseZapNode);
export const ExternalLink = icon(ExternalLinkNode);
export const FileText = icon(FileTextNode);
export const Folder = icon(FolderNode);
export const HardDriveDownload = icon(HardDriveDownloadNode);
export const House = icon(HouseNode);
export const ImagePlus = icon(ImagePlusNode);
export const Languages = icon(LanguagesNode);
export const LoaderCircle = icon(LoaderCircleNode);
export const Menu = icon(MenuNode);
export const MessageSquare = icon(MessageSquareNode);
export const MessageSquareCode = icon(MessageSquareCodeNode);
export const MessagesSquare = icon(MessagesSquareNode);
export const MoreHorizontal = icon(MoreHorizontalNode);
export const PanelLeft = icon(PanelLeftNode);
export const Pause = icon(PauseNode);
export const Pencil = icon(PencilNode);
export const Play = icon(PlayNode);
export const Plus = icon(PlusNode);
export const RefreshCw = icon(RefreshCwNode);
export const Route = icon(RouteNode);
export const Search = icon(SearchNode);
export const Settings = icon(SettingsNode);
export const Square = icon(SquareNode);
export const SquarePen = icon(SquarePenNode);
export const Trash2 = icon(Trash2Node);
export const Upload = icon(UploadNode);
export const WandSparkles = icon(WandSparklesNode);
export const WifiOff = icon(WifiOffNode);
export const WifiPen = icon(WifiPenNode);
export const Workflow = icon(WorkflowNode);
export const Wrench = icon(WrenchNode);
export const X = icon(XNode);
export const Zap = icon(ZapNode);
