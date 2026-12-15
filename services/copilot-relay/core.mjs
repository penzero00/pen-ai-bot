import { timingSafeEqual } from "node:crypto";

export function bearerMatches(header, expected) {
  if (typeof header !== "string" || !expected) return false;
  const match = /^Bearer ([^\s]+)$/i.exec(header);
  if (!match) return false;
  const provided = Buffer.from(match[1]);
  const configured = Buffer.from(expected);
  return provided.length === configured.length && timingSafeEqual(provided, configured);
}

export function normalizeChatRequest(body) {
  if (!body || body.model !== "auto" || !Array.isArray(body.messages) ||
      body.messages.length < 1 || body.messages.length > 4) {
    throw new Error("invalid_request");
  }
  let system = "";
  let user = "";
  for (const message of body.messages) {
    if (!message || !["system", "user"].includes(message.role) ||
        typeof message.content !== "string" || message.content.length > 1800) {
      throw new Error("invalid_request");
    }
    if (message.role === "system") system = message.content;
    else user += `${user ? "\n" : ""}${message.content}`;
  }
  if (!user || system.length > 1800 || user.length > 1800) throw new Error("invalid_request");
  return { system, user };
}

export function pickQuotaSnapshot(result) {
  const snapshots = result?.quotaSnapshots;
  if (!snapshots || typeof snapshots !== "object") return null;
  const entries = Array.isArray(snapshots)
    ? snapshots.map((snapshot) => [snapshot?.quotaType || snapshot?.kind, snapshot])
    : Object.entries(snapshots);
  const selected = entries.find(([kind]) => kind === "premium_interactions") ||
    entries.find(([kind]) => kind === "chat/completions") ||
    entries.find(([, snapshot]) => snapshot && Number.isFinite(snapshot.remainingPercentage));
  if (!selected) return null;
  const [kind, snapshot] = selected;
  if (!kind || !Number.isFinite(snapshot?.remainingPercentage) ||
      !Number.isFinite(snapshot?.usedRequests) ||
      !Number.isFinite(snapshot?.entitlementRequests)) return null;
  const quota = {
    quotaKind: String(kind).slice(0, 24),
    remainingPercentage: snapshot.remainingPercentage,
    usedRequests: snapshot.usedRequests,
    entitlementRequests: snapshot.entitlementRequests
  };
  if (typeof snapshot.resetDate === "string" && Number.isFinite(Date.parse(snapshot.resetDate))) {
    quota.resetDate = snapshot.resetDate.slice(0, 31);
  }
  return quota;
}

export function assistantText(message) {
  const text = message?.data?.content;
  if (typeof text !== "string" || !text.trim()) throw new Error("empty_response");
  return text;
}
