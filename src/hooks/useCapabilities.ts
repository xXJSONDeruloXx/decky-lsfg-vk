import { useEffect, useState } from "react";
import { getCapabilities, type Capabilities, type WorkaroundState } from "../api/lsfgApi";

const LEGACY_WORKAROUND_STATE: WorkaroundState = {
  dxvkFrameRate: 0,
  disableGamescopeWsi: true,
  disableHdr: true,
  disableSteamdeckMode: false,
  disableVkbasalt: false,
  enableZink: false,
};

let pending: Promise<Capabilities> | null = null;

function loadCapabilities(): Promise<Capabilities> {
  if (!pending) {
    pending = getCapabilities().catch((error: unknown) => {
      pending = null;
      return { success: false, error: String(error) };
    });
  }
  return pending;
}

export async function loadDefaultWorkaroundState(): Promise<WorkaroundState> {
  const capabilities = await loadCapabilities();
  return { ...(capabilities.default_workaround_state || LEGACY_WORKAROUND_STATE) };
}

export function useCapabilities(): Capabilities | null {
  const [capabilities, setCapabilities] = useState<Capabilities | null>(null);
  useEffect(() => {
    let active = true;
    loadCapabilities().then((value) => {
      if (active) setCapabilities(value);
    });
    return () => {
      active = false;
    };
  }, []);
  return capabilities;
}
