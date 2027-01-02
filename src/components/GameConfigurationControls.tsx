import { useEffect, useState } from "react";
import { useCapabilities } from "../hooks/useCapabilities";
import { getWorkaroundState } from "../api/lsfgApi";
import { ConfigurationData } from "../config/configSchema";
import type { GameTarget } from "../hooks/useGameConfiguration";
import { ConfigurationSection } from "./ConfigurationSection";
import { HexagonStatusPanel } from "./HexagonStatusPanel";
import { FpsMultiplierControl } from "./FpsMultiplierControl";
import { WorkaroundsSection } from "./WorkaroundsSection";

interface Props {
  config: ConfigurationData;
  onConfigChange: (fieldName: keyof ConfigurationData, value: boolean | number | string | string[]) => Promise<void>;
  autoFocusFpsMultiplier?: boolean;
  onFpsMultiplierFocused?: () => void;
  showWorkarounds?: boolean;
  workaroundTarget?: Pick<GameTarget, "appid" | "nonSteam">;
  onRepairWorkaround?: () => Promise<boolean>;
}

export function GameConfigurationControls({
  config,
  onConfigChange,
  autoFocusFpsMultiplier,
  onFpsMultiplierFocused,
  showWorkarounds = false,
  workaroundTarget,
  onRepairWorkaround,
}: Props) {
  const [npu, setNpu] = useState(false);
  const arm64 = useCapabilities()?.hexagon_arm64 === true;
  const appId = workaroundTarget?.appid;
  const npuEnabled = Boolean(arm64 && appId && npu);
  // Now Playing hides the workarounds editor but uses the same per-game limit.
  useEffect(() => {
    if (!arm64 || showWorkarounds || !appId) return;
    let current = true;
    setNpu(false);
    void getWorkaroundState(appId).then((result) => {
      if (current) setNpu(Boolean(result.state?.useHexagon));
    }).catch(() => {
      if (current) setNpu(false);
    });
    return () => { current = false; };
  }, [appId, arm64, showWorkarounds]);

  return (
    <>
      {arm64 && appId && (npu || !showWorkarounds) && (
        <HexagonStatusPanel key={appId} appId={appId} enabled={npu} />
      )}
      <FpsMultiplierControl
        npu={npuEnabled}
        config={config}
        onConfigChange={onConfigChange}
        autoFocus={autoFocusFpsMultiplier}
        onAutoFocus={onFpsMultiplierFocused}
      />
      <ConfigurationSection config={config} onConfigChange={onConfigChange} npu={npuEnabled} />
      {showWorkarounds && workaroundTarget && (
        <WorkaroundsSection
          onNpuChange={setNpu}
          appId={workaroundTarget.appid}
          nonSteam={workaroundTarget.nonSteam}
          onRepair={onRepairWorkaround}
        />
      )}
    </>
  );
}
