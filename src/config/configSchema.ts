export {
  ConfigFieldType,
  ConfigField,
  CONFIG_SCHEMA,
  ConfigurationData,
  getFieldNames,
  getDefaults,
  getFieldTypes,
  DLL, NO_FP16, ACTIVE_IN, PACING_MODE, MULTIPLIER, FLOW_SCALE,
  PERFORMANCE_MODE, OVERRIDE_PRESENT_MODE, PRESERVE_SWAPCHAIN_IMAGE_COUNT,
  MODEL
} from './generatedConfigSchema';

export type HdrMode = "off" | "hdr10" | "scrgb" | "custom";

const HDR_MODES: Record<Exclude<HdrMode, "custom">, { color_space: string; transfer_function: string }> = {
  off: { color_space: "srgb", transfer_function: "srgb" },
  hdr10: { color_space: "hdr10", transfer_function: "pq" },
  scrgb: { color_space: "scrgb", transfer_function: "linear" },
};

export function hdrModeOf(config: { color_space?: string; transfer_function?: string }): HdrMode {
  const colorSpace = config.color_space || "srgb";
  const transferFunction = config.transfer_function || "srgb";
  for (const [mode, value] of Object.entries(HDR_MODES)) {
    if (value.color_space === colorSpace && value.transfer_function === transferFunction) return mode as HdrMode;
  }
  return "custom";
}
