import { Focusable, PanelSectionRow, SliderField } from "@decky/ui";
import { useEffect, useRef } from "react";
import { ConfigurationData } from "../config/configSchema";
import { MULTIPLIER } from "../config/generatedConfigSchema";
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
  }, [autoFocus, onAutoFocus]);

  const label = npu ? t("CONFIG_HEXAGON_LIMIT", "NPU multiplier limit") : "FPS multiplier";
  const limit = npu ? 4 : 6;
  const value = Math.min(config.multiplier, limit);
  const multiplierLabel = value === 1
    ? t("MULTIPLIER_OFF", "Off")
    : `${value}x`;

  return (
    <PanelSectionRow>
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
    </PanelSectionRow>
  );
}
