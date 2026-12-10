window.sharedRuns = (window.sharedRuns || 0) + 1;
export const label = "shared";
export function tag(x) { window.viteLog.push(x); return x + " " + label; }
