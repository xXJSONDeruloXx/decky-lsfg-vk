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
  npu?: boolean;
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

export function ConfigurationSection({ config, onConfigChange, layerV21 = true, hdrReady = true, npu = false }: ConfigurationSectionProps) {
  const capabilities = useCapabilities();
  const hdrMode = hdrModeOf(config);
  const showHdr = layerV21 && hdrReady && (capabilities?.gamescope_wsi_ready === true || hdrMode !== "off");
  const hdrOptions = hdrMode === "custom"
    ? [...HDR_OPTIONS, { data: "custom" as HdrMode, label: "Custom" }]
    : HDR_OPTIONS;

  return <>
    {layerV21 && npu && (
      <PanelSectionRow>
        <DropdownItem
          label={t("CONFIG_HEXAGON_MODE", "NPU model")}
          description={t("CONFIG_HEXAGON_MODE_DESC", "LSFG 3.1 automatically selects Tier 1 or Tier 2. LSFG 4 uses Tier 1. Restart after changing the model or backend.")}
          rgOptions={[
            { data: "auto31", label: "LSFG 3.1" },
            { data: "hybrid4", label: "LSFG 4" },
          ]}
          selectedOption={config.hexagon_mode === "hybrid4" ? "hybrid4" : "auto31"}
          onChange={(option) => {
            if ((option.data === "hybrid4") !== (config.hexagon_mode === "hybrid4"))
              void onConfigChange("hexagon_mode", option.data);
          }}
        />
      </PanelSectionRow>
    )}
    {layerV21 && npu && config.hexagon_mode !== "hybrid4" && (
      <PanelSectionRow>
        <DropdownItem
          label={t("HEX_BACKEND", "Advanced · 3.1 backend")}
          description={t("HEX_BACKEND_DESC", "Auto prefers Tier 2 when it can finish in time. Tier 1 uses the GPU for synthesis and requires lsfg-vk.dll.")}
          rgOptions={[
            { data: "auto31", label: t("HEX_BACKEND_AUTO", "Auto") },
            { data: "hybrid31", label: "Tier 1 · NPU + GPU" },
            { data: "tier2", label: "Tier 2 · NPU" },
          ]}
          selectedOption={config.hexagon_mode || "auto31"}
          onChange={(option) => onConfigChange("hexagon_mode", option.data)}
        />
      </PanelSectionRow>
    )}
    {layerV21 && !npu && (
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
      <SliderField
        label={`${npu ? t("CONFIG_HEXAGON_FLOW", "Flow Scale") : "Flow Scale"} (${Math.round(config.flow_scale * 100)}%)`}
        description={npu && config.hexagon_mode === "hybrid4"
          ? t("CONFIG_HEXAGON_FLOW4", "The effective scale depends on aspect ratio and available NPU memory. NPU upscaling can lower the limit. Output stays full size.")
          : npu ? t("CONFIG_HEXAGON_FLOW_DESC", "Lower values reduce motion estimation work but can increase ghosting. The NPU keeps at least 256 pixels on the shorter side. Output resolution stays the same.") : undefined}
        value={config.flow_scale} min={0.25} max={1} step={0.01}
        onChange={(value) => onConfigChange(FLOW_SCALE, value)}
      />
    </PanelSectionRow>
    {!npu && (
      <PanelSectionRow>
        <ToggleField label="Performance Mode" checked={config.performance_mode} onChange={(value) => onConfigChange(PERFORMANCE_MODE, value)} />
      </PanelSectionRow>
    )}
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
