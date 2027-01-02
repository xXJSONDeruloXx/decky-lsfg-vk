import { useEffect, useState } from "react";
import { PanelSectionRow } from "@decky/ui";
import { getHexagonStatus, type HexagonStatus } from "../api/lsfgApi";
import t from "../i18n/i18n";

const labels = {
  active: ["HEX_ACTIVE", "Active"],
  starting: ["HEX_STARTING", "Starting"],
  waiting: ["HEX_WAITING", "Waiting"],
  ready: ["HEX_READY", "Ready"],
  off: ["HEX_OFF", "Off"],
  idle: ["HEX_IDLE", "No live data"],
  error: ["HEX_ERROR", "Status unavailable"],
} as const;

export function HexagonStatusPanel({ appId, enabled }: { appId: string; enabled: boolean }) {
  const [sample, setSample] = useState<HexagonStatus | null>();
  useEffect(() => {
    let closed = false;
    let timer: ReturnType<typeof setTimeout>;
    const refresh = async () => {
      const value = await getHexagonStatus(appId).catch(() => null);
      if (closed) return;
      setSample(value);
      timer = setTimeout(refresh, 1000);
    };
    void refresh();
    return () => { closed = true; clearTimeout(timer); };
  }, [appId]);

  if (sample === undefined || (!enabled && (!sample || sample.state === "idle"))) return null;
  const state = sample?.state ?? "error";
  const active = state === "active";
  const color = active ? "#6ee7ae" : ["off", "idle"].includes(state) ? "#b0c2d1" : "#ffd18b";
  const [key, fallback] = labels[state];
  const reduced = active && (sample?.rate ?? 0) < (sample?.target ?? 0);
  const fps = (active || sample?.target_fps) && sample?.source !== undefined && sample.submitted !== undefined
    ? `${Math.round(sample.source)} → ${Math.round(sample.submitted)} FPS` : null;

  return (
    <PanelSectionRow>
      <div style={{ display: "flex", alignItems: "center", justifyContent: "space-between",
        width: "100%", flexWrap: "wrap", columnGap: 6, fontSize: 13, lineHeight: "20px", whiteSpace: "nowrap" }}>
        <span style={{ color, overflow: "hidden", textOverflow: "ellipsis" }}>
          ● {sample?.model && `LSFG ${sample.model} · `} {sample?.tier ? `Tier ${sample.tier}` : "NPU"} {t(key, fallback)}
          {sample?.target_fps ? (
            <span style={{ color: reduced ? "#ffd18b" : undefined }}> {reduced ? "↓" : ""}{t("HEX_TARGET", "Target")} {Math.min(sample.target_fps, sample.refresh_hz ?? sample.target_fps)}</span>
          ) : active && sample?.rate && (
            <span style={{ color: reduced ? "#ffd18b" : undefined }}> {reduced ? "↓" : ""}{sample.rate}×</span>
          )}
        </span>
        {fps && <span style={{ fontVariantNumeric: "tabular-nums" }}>{fps}</span>}
        {sample?.frame_ms !== undefined && (
          <span style={{ width: "100%", color: "#b0c2d1", fontVariantNumeric: "tabular-nums" }}>
            {t("HEX_SOURCE_TIME", "Source")} {sample.frame_ms.toFixed(1)} ms
            {sample.low_fps !== undefined && ` · 1% Low ${sample.low_fps.toFixed(1)} FPS`}
          </span>
        )}
        {(sample?.refresh_hz || sample?.flow_percent || sample?.timed) && (
          <span style={{ width: "100%", color: "#b0c2d1" }}>
            {[sample.refresh_hz && `${sample.refresh_hz} Hz`,
              sample.flow_percent && `${t("CONFIG_FLOW_SCALE", "Flow scale")} ${sample.flow_percent}%`,
              sample.relative ? "VK_EXT_present_timing" : sample.timed && "VK_GOOGLE_display_timing"
            ].filter(Boolean).join(" · ")}
          </span>
        )}
      </div>
    </PanelSectionRow>
  );
}
