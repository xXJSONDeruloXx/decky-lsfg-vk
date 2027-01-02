import { DropdownItem, PanelSectionRow, ToggleField, SliderField } from "@decky/ui";
import { ConfigurationData, hdrModeOf, type HdrMode } from "../config/configSchema";
import { FLOW_SCALE, MODEL, PERFORMANCE_MODE, OVERRIDE_PRESENT_MODE, PRESERVE_SWAPCHAIN_IMAGE_COUNT } from "../config/configSchema";
import { useCapabilities } from "../hooks/useCapabilities";
import t from "../i18n/i18n";

interface ConfigurationSectionProps {
  config: ConfigurationData;
  onConfigChange: (fieldName: keyof ConfigurationData, value: boolean | number | string | string[]) => Promise<void>;
  layerV21?: boolean;
  hdrReady?: boolean;
}

export function ConfigurationSection({ config, onConfigChange, layerV21 = true, hdrReady = true }: ConfigurationSectionProps) {
  const capabilities = useCapabilities();
  const hdrMode = hdrModeOf(config);
  const showHdr = layerV21 && hdrReady && (capabilities?.gamescope_wsi_ready === true || hdrMode !== "off");
  const modelOptions = [
    { data: "default", label: t("CONFIG_MODEL_AUTO", "Auto") },
    { data: "lsfg-4.0", label: "LSFG 4" },
    { data: "lsfg-3.1", label: "LSFG 3.1" },
  ];
  const baseHdrOptions: { data: HdrMode; label: string }[] = [
    { data: "off", label: t("CONFIG_BASE_FPS_CAP_OFF", "Off") },
    { data: "hdr10", label: "HDR10" },
    { data: "scrgb", label: "scRGB" },
  ];
  const hdrOptions = hdrMode === "custom"
    ? [...baseHdrOptions, { data: "custom" as HdrMode, label: t("CONFIG_HDR_CUSTOM", "Custom") }]
    : baseHdrOptions;

  return <>
    {layerV21 && (
      <PanelSectionRow>
        <DropdownItem
          label={t("CONFIG_MODEL", "Model")}
          rgOptions={modelOptions}
          selectedOption={config.model || "default"}
          onChange={(option) => onConfigChange(MODEL, option.data)}
        />
      </PanelSectionRow>
    )}
    <PanelSectionRow>
      <SliderField label={`${t("CONFIG_FLOW_SCALE", "Flow Scale")} (${Math.round(config.flow_scale * 100)}%)`} value={config.flow_scale} min={0.25} max={1} step={0.01} onChange={(value) => onConfigChange(FLOW_SCALE, value)} />
    </PanelSectionRow>
    <PanelSectionRow>
      <ToggleField label={t("CONFIG_PERFORMANCE_MODE", "Performance Mode")} checked={config.performance_mode} onChange={(value) => onConfigChange(PERFORMANCE_MODE, value)} />
    </PanelSectionRow>
    {showHdr && (
      <PanelSectionRow>
        <DropdownItem
          label={t("CONFIG_HDR_OUTPUT", "HDR Output")}
          rgOptions={hdrOptions}
          selectedOption={hdrMode}
          onChange={(option) => {
            if (option.data !== "custom") void onConfigChange("hdr_mode", option.data);
          }}
        />
      </PanelSectionRow>
    )}
    <PanelSectionRow>
      <ToggleField label={t("CONFIG_PRESENT_MODE_OVERRIDE", "Present Mode Override")} checked={config.override_present_mode} onChange={(value) => onConfigChange(OVERRIDE_PRESENT_MODE, value)} />
    </PanelSectionRow>
    <PanelSectionRow>
      <ToggleField label={t("CONFIG_PRESERVE_SWAPCHAIN_IMAGE_COUNT", "Preserve Swapchain Image Count")} checked={config.preserve_swapchain_image_count} onChange={(value) => onConfigChange(PRESERVE_SWAPCHAIN_IMAGE_COUNT, value)} />
    </PanelSectionRow>
  </>;
}
