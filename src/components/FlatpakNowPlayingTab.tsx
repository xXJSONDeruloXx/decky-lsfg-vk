import { Focusable } from "@decky/ui";
import type { FlatpakApp, LsfgConfig } from "../api/lsfgApi";
import type { GameTarget } from "../utils/gameTargets";
import t from "../i18n/i18n";
import { ConfigurationSection } from "./ConfigurationSection";
import { FpsMultiplierControl } from "./FpsMultiplierControl";
import { NowPlayingSummary } from "./NowPlayingSummary";

interface Props {
  app: FlatpakApp;
  launcher: GameTarget | null;
  onConfigChange: (appId: string, config: LsfgConfig) => Promise<boolean>;
}

export function FlatpakNowPlayingTab({ app, launcher, onConfigChange }: Props) {
  if (!app.config) return null;
  const changeConfig = async (
    field: keyof LsfgConfig,
    value: boolean | number | string | string[],
  ) => {
    await onConfigChange(app.app_id, { ...app.config!, [field]: value });
  };

  return (
    <Focusable>
      <NowPlayingSummary
        title={launcher?.name || app.app_name}
        details={[
          launcher
            ? (launcher.source === "nonSteam" ? t("NOW_PLAYING_STEAM_SHORTCUT", "Steam shortcut") : "Steam")
            : "Flatpak",
          launcher && launcher.name !== app.app_name
            ? t("NOW_PLAYING_RUNNING_IN", "Running in {app}").replace("{app}", app.app_name)
            : null,
          launcher ? "Flatpak" : null,
          t("NOW_PLAYING_CONTROLS_PROFILE", "Controls: {name} profile").replace("{name}", app.app_name),
        ].filter((detail): detail is string => detail !== null)}
      />
      <FpsMultiplierControl config={app.config} onConfigChange={changeConfig} />
      <ConfigurationSection config={app.config} onConfigChange={changeConfig} layerV21={app.layer_v21 === true} hdrReady={app.hdr_ready === true} />
    </Focusable>
  );
}
