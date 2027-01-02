import { DropdownItem, Focusable, PanelSectionRow, SliderField, ToggleField } from "@decky/ui";
import { useEffect, useRef } from "react";
import { ConfigurationData } from "../config/configSchema";
import { HEXAGON_AUTO, MULTIPLIER } from "../config/generatedConfigSchema";
import t from "../i18n/i18n";

interface FpsMultiplierControlProps {
  config: ConfigurationData;
  onConfigChange: (fieldName: keyof ConfigurationData, value: boolean | number | string | string[]) => Promise<void>;
  npu?: boolean;
  autoFocus?: boolean;
  onAutoFocus?: () => void;
}

export function FpsMultiplierControl({
  config,
  onConfigChange,
  npu = false,
  autoFocus = false,
  onAutoFocus,
}: FpsMultiplierControlProps) {
  const focusableRef = useRef<HTMLDivElement>(null);
  const target = npu ? config.target_fps ?? 0 : 0;
  const adaptive = target > 0;

  useEffect(() => {
    if (!autoFocus) return;
    const frame = requestAnimationFrame(() => {
      const target = focusableRef.current?.querySelector<HTMLElement>(
        '[role="button"], [role="slider"]',
      );
      target?.focus();
      onAutoFocus?.();
    });
    return () => cancelAnimationFrame(frame);
  }, [autoFocus, onAutoFocus, adaptive]);

  const auto = config.hexagon_auto !== false;
  const label = !npu ? "FPS multiplier" : auto
    ? t("CONFIG_HEXAGON_LIMIT", "NPU multiplier limit")
    : t("CONFIG_HEXAGON_FIXED", "Fixed NPU multiplier");
  const limit = npu ? 4 : 6;
  const value = Math.min(config.multiplier, limit);
  const multiplierLabel = value === 1
    ? t("MULTIPLIER_OFF", "Off")
    : `${value}x`;

  return <>
    {npu && (
      <PanelSectionRow>
        <Focusable ref={adaptive ? focusableRef : undefined} noFocusRing>
          <DropdownItem
            label={t("CONFIG_FPS_OUTPUT", "Output mode")}
            description={t("CONFIG_HEXAGON_TARGET_DESC", "Adaptive mode adds up to 3 frames per original and stops adding frames at the target. Actual FPS depends on load.")}
            rgOptions={[
              { data: 0, label: t("CONFIG_HEXAGON_MULTIPLIER", "Multiplier") },
              { data: 60, label: t("CONFIG_HEXAGON_60", "Adaptive 60 FPS") },
              { data: 90, label: t("CONFIG_HEXAGON_90", "Adaptive 90 FPS") },
              { data: 120, label: t("CONFIG_HEXAGON_120", "Adaptive 120 FPS") },
            ]}
            selectedOption={target}
            onChange={(option) => onConfigChange("target_fps", option.data)}
          />
        </Focusable>
      </PanelSectionRow>
    )}
    <PanelSectionRow>
      {adaptive ? (
        <ToggleField
          label={t("CONFIG_HEXAGON_ADAPTIVE_ENABLED", "Enable adaptive frame generation")}
          checked={value > 1}
          onChange={(enabled) => onConfigChange(MULTIPLIER, enabled ? 2 : 1)}
        />
      ) : (
        <Focusable ref={focusableRef} noFocusRing>
          <SliderField
            label={`${label} · ${multiplierLabel}`}
            value={value}
            min={1}
            max={limit}
            step={1}
            notchCount={limit}
            notchLabels={[
              { notchIndex: 0, label: "OFF", value: 1 },
              { notchIndex: 1, label: "2X", value: 2 },
              { notchIndex: 2, label: "3X", value: 3 },
              { notchIndex: 3, label: "4X", value: 4 },
              { notchIndex: 4, label: "5X", value: 5 },
              { notchIndex: 5, label: "6X", value: 6 },
            ].slice(0, limit)}
            notchTicksVisible={true}
            showValue={false}
            onChange={(value) => void onConfigChange(MULTIPLIER, value)}
          />
        </Focusable>
      )}
    </PanelSectionRow>
    {npu && !adaptive && (
      <PanelSectionRow>
        <ToggleField
          label={t("CONFIG_HEXAGON_AUTO", "Auto-adjust multiplier")}
          description={t("CONFIG_HEXAGON_AUTO_DESC", "Reduce the multiplier below 70% frame delivery over 3 seconds. Turn off to keep the selected multiplier and skip late frames.")}
          checked={auto}
          onChange={(value) => onConfigChange(HEXAGON_AUTO, value)}
        />
      </PanelSectionRow>
    )}
  </>;
}
