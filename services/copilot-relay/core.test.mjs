import test from "node:test";
import assert from "node:assert/strict";
import {
  assistantText,
  bearerMatches,
  normalizeChatRequest,
  pickQuotaSnapshot
} from "./core.mjs";

test("bearer secret comparison requires the exact token", () => {
  assert.equal(bearerMatches("Bearer correct-secret", "correct-secret"), true);
  assert.equal(bearerMatches("Bearer wrong-secret", "correct-secret"), false);
  assert.equal(bearerMatches("correct-secret", "correct-secret"), false);
});

test("chat input is constrained to bounded system/user messages", () => {
  assert.deepEqual(normalizeChatRequest({
    model: "auto",
    messages: [
      { role: "system", content: "system" },
      { role: "user", content: "hello" }
    ]
  }), { system: "system", user: "hello" });
  assert.throws(() => normalizeChatRequest({ model: "auto", messages: [] }));
  assert.throws(() => normalizeChatRequest({
    model: "auto",
    messages: [{ role: "user", content: "x".repeat(1801) }]
  }));
  assert.throws(() => normalizeChatRequest({
    model: "auto",
    messages: [{ role: "assistant", content: "not-an-input-role" }]
  }));
});

test("quota snapshots preserve and label the SDK quota kind", () => {
  assert.deepEqual(pickQuotaSnapshot({
    quotaSnapshots: {
      premium_interactions: {
        remainingPercentage: 80,
        usedRequests: 2,
        entitlementRequests: 10,
        resetDate: "2026-12-08T00:00:00Z"
      }
    }
  }), {
    quotaKind: "premium_interactions",
    remainingPercentage: 80,
    usedRequests: 2,
    entitlementRequests: 10,
    resetDate: "2026-12-08T00:00:00Z"
  });
  assert.equal(pickQuotaSnapshot({
    quotaSnapshots: {
      premium_interactions: {
        remainingPercentage: 80,
        usedRequests: 2,
        entitlementRequests: 10,
        resetDate: "not-a-date"
      }
    }
  }).resetDate, undefined);
  assert.equal(pickQuotaSnapshot({ quotaSnapshots: {} }), null);
});

test("assistant response must contain actual text", () => {
  assert.equal(assistantText({ data: { content: "hello" } }), "hello");
  assert.throws(() => assistantText({ data: { content: "" } }));
});
