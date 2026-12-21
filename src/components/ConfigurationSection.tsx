import { DropdownItem, PanelSectionRow, ToggleField, SliderField } from "@decky/ui";
import { ConfigurationData, hdrModeOf, type HdrMode } from "../config/configSchema";
import { FLOW_SCALE, MODEL, PERFORMANCE_MODE, OVERRIDE_PRESENT_MODE, PRESERVE_SWAPCHAIN_IMAGE_COUNT } from "../config/configSchema";
import { useCapabilities } from "../hooks/useCapabilities";

interface ConfigurationSectionProps {
  config: ConfigurationData;
  onConfigChange: (fieldName: keyof ConfigurationData, value: boolean | number | string | string[]) => Promise<void>;
  layerV21?: boolean;
  hdrReady?: boolean;
}

const MODEL_OPTIONS = [
  { data: "default", label: "Auto" },
  { data: "lsfg-4.0", label: "LSFG 4" },
  { data: "lsfg-3.1", label: "LSFG 3.1" },
];

const HDR_OPTIONS: { data: HdrMode; label: string }[] = [
  { data: "off", label: "Off" },
  { data: "hdr10", label: "HDR10" },
  { data: "scrgb", label: "scRGB" },
];

export function ConfigurationSection({ config, onConfigChange, layerV21 = true, hdrReady = true }: ConfigurationSectionProps) {
  const capabilities = useCapabilities();
  const v21 = layerV21 && capabilities?.layer_v21 === true;
  const hdrMode = hdrModeOf(config);
  const showHdr = v21 && hdrReady && (capabilities?.gamescope_wsi_ready === true || hdrMode !== "off");
  const hdrOptions = hdrMode === "custom"
    ? [...HDR_OPTIONS, { data: "custom" as HdrMode, label: "Custom" }]
    : HDR_OPTIONS;

  return <>
    {v21 && (
      <PanelSectionRow>
        <DropdownItem
          label="Model"
          rgOptions={MODEL_OPTIONS}
          selectedOption={config.model || "default"}
          onChange={(option) => onConfigChange(MODEL, option.data)}
        />
      </PanelSectionRow>
    )}
    <PanelSectionRow>
      <SliderField label={`Flow Scale (${Math.round(config.flow_scale * 100)}%)`} value={config.flow_scale} min={0.25} max={1} step={0.01} onChange={(value) => onConfigChange(FLOW_SCALE, value)} />
    </PanelSectionRow>
    <PanelSectionRow>
      <ToggleField label="Performance Mode" checked={config.performance_mode} onChange={(value) => onConfigChange(PERFORMANCE_MODE, value)} />
    </PanelSectionRow>
    {showHdr && (
      <PanelSectionRow>
        <DropdownItem
          label="HDR Output"
          rgOptions={hdrOptions}
          selectedOption={hdrMode}
          onChange={(option) => {
            if (option.data !== "custom") void onConfigChange("hdr_mode", option.data);
          }}
        />
      </PanelSectionRow>
    )}
    <PanelSectionRow>
      <ToggleField label="Present Mode Override" checked={config.override_present_mode} onChange={(value) => onConfigChange(OVERRIDE_PRESENT_MODE, value)} />
    </PanelSectionRow>
    <PanelSectionRow>
      <ToggleField label="Preserve Swapchain Image Count" checked={config.preserve_swapchain_image_count} onChange={(value) => onConfigChange(PRESERVE_SWAPCHAIN_IMAGE_COUNT, value)} />
    </PanelSectionRow>
  </>;
}
