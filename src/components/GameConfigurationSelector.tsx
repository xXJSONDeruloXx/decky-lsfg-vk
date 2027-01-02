import { ButtonItem, ConfirmModal, Field, PanelSectionRow, showModal } from "@decky/ui";
import { useEffect, useRef } from "react";
import type { GameTarget, KnownGameSource } from "../utils/gameTargets";
import t, { localizedSourceLabel } from "../i18n/i18n";
import { CollapsibleItemGroup, collapsibleItemGroupStyles, usePersistentCollapsed } from "./CollapsibleItemGroup";

interface Props {
  targets: GameTarget[];
  runningGame: GameTarget | null;
  source: KnownGameSource;
  bulkOperationBusy: boolean;
  onSelect: (appid: string) => void;
  onEnableAll: (source: KnownGameSource) => Promise<void>;
  onResetAll: (source: KnownGameSource) => Promise<void>;
  focusConfiguredToggle?: boolean;
  onConfiguredToggleFocused?: () => void;
}

const ENABLED_COLLAPSED_KEY = "lsfg-enabled-games-collapsed-v4";
const AVAILABLE_COLLAPSED_KEY = "lsfg-available-games-collapsed-v3";

function targetDescription(game: GameTarget): string {
  if (game.isFlatpakShortcut) return t("SELECTOR_NON_STEAM_FLATPAK_HINT", "Non-Steam | Use Flatpak Tab");
  return game.source === "unknown"
    ? t("SELECTOR_UNKNOWN_SOURCE_DESC", "Unknown source · excluded from bulk actions")
    : localizedSourceLabel(game.source);
}

export function GameConfigurationSelector({
  targets,
  runningGame,
  source,
  bulkOperationBusy,
  onSelect,
  onEnableAll,
  onResetAll,
  focusConfiguredToggle = false,
  onConfiguredToggleFocused,
}: Props) {
  const sortGames = (games: GameTarget[]) => [...games].sort((a, b) => {
    if (a.appid === runningGame?.appid) return -1;
    if (b.appid === runningGame?.appid) return 1;
    return a.name.localeCompare(b.name);
  });
  const enabledGames = sortGames(targets.filter((game) => game.configured));
  const availableGames = sortGames(targets.filter((game) => !game.configured));
  const enableableGames = availableGames.filter((game) => game.source === source && !game.isFlatpakShortcut);
  const removableGames = enabledGames.filter((game) => game.source === source && !game.isFlatpakShortcut);
  const sourceName = source === "nonSteam"
    ? t("SELECTOR_SOURCE_NON_STEAM", "non-Steam shortcuts")
    : t("SELECTOR_SOURCE_STEAM", "Steam games");
  const emptyDescription = source === "nonSteam"
    ? t("SELECTOR_EMPTY_NON_STEAM", "Steam has not reported any eligible non-Steam shortcuts")
    : t("SELECTOR_EMPTY_STEAM", "Steam has not reported any eligible installed games");
  const toItem = (game: GameTarget) => ({
    id: game.appid,
    label: game.name,
    description: targetDescription(game),
    disabled: game.isFlatpakShortcut,
  });
  const [enabledCollapsed, toggleEnabled] = usePersistentCollapsed(`${ENABLED_COLLAPSED_KEY}-${source}`);
  const [availableCollapsed, toggleAvailable] = usePersistentCollapsed(`${AVAILABLE_COLLAPSED_KEY}-${source}`);
  const enabledToggleRef = useRef<HTMLDivElement>(null);

  useEffect(() => {
    if (!focusConfiguredToggle) return;
    const frame = requestAnimationFrame(() => {
      enabledToggleRef.current?.querySelector<HTMLElement>('[role="button"], button')?.focus();
      onConfiguredToggleFocused?.();
    });
    return () => cancelAnimationFrame(frame);
  }, [enabledGames.length, focusConfiguredToggle, onConfiguredToggleFocused]);

  const confirmResetAll = () => {
    showModal(
      <ConfirmModal
        strTitle={t("SELECTOR_REMOVE_ALL_TITLE", "Remove all {source} profiles?").replace("{source}", sourceName)}
        strOKButtonText={t("COMMON_REMOVE_ALL", "Remove all")}
        strCancelButtonText={t("PROFILE_CANCEL_BTN", "Cancel")}
        onOK={() => void onResetAll(source)}
        onCancel={() => {}}
      />,
    );
  };

  const confirmEnableAll = () => {
    showModal(
      <ConfirmModal
        strTitle={t("SELECTOR_ENABLE_ALL_TITLE", "Enable all available {source}?").replace("{source}", sourceName)}
        strDescription={t("SELECTOR_ENABLE_ALL_DESC", "Create individual LSFG-VK profiles for every available {source}. Unknown-source profiles are excluded. Flatpak profiles are managed separately in the Flatpak tab.").replace("{source}", sourceName)}
        strOKButtonText={t("COMMON_ENABLE_ALL", "Enable all")}
        strCancelButtonText={t("PROFILE_CANCEL_BTN", "Cancel")}
        onOK={() => void onEnableAll(source)}
        onCancel={() => {}}
      />,
    );
  };

  return (
    <>
      <style>
        {collapsibleItemGroupStyles}
      </style>
      {targets.length === 0 && (
        <PanelSectionRow>
          <Field label={t("SELECTOR_NO_GAMES_FOUND", "No {source} found").replace("{source}", sourceName)} description={emptyDescription} />
        </PanelSectionRow>
      )}
      <CollapsibleItemGroup
        title={t("COMMON_ENABLED", "Enabled")}
        items={enabledGames.map(toItem)}
        collapsed={enabledCollapsed}
        onToggle={toggleEnabled}
        onSelect={onSelect}
        toggleRef={enabledToggleRef}
      />
      <CollapsibleItemGroup
        title={t("COMMON_AVAILABLE", "Available")}
        items={availableGames.map(toItem)}
        collapsed={availableCollapsed}
        onToggle={toggleAvailable}
        onSelect={onSelect}
      />
      {enableableGames.length > 0 && (
        <PanelSectionRow>
          <ButtonItem layout="below" onClick={confirmEnableAll} disabled={bulkOperationBusy}>
            {t("SELECTOR_ENABLE_ALL_BTN", "Enable all {source}").replace("{source}", sourceName)}
          </ButtonItem>
        </PanelSectionRow>
      )}
      <PanelSectionRow>
        <ButtonItem
          layout="below"
          onClick={confirmResetAll}
          disabled={bulkOperationBusy || removableGames.length === 0}
        >
          {t("SELECTOR_REMOVE_ALL_BTN", "Remove all {source} profiles").replace("{source}", localizedSourceLabel(source))}
        </ButtonItem>
      </PanelSectionRow>
    </>
  );
}
