import { createServer } from "node:http";
import { CopilotClient, RuntimeConnection } from "@microsoft/copilot-sdk";
import { homedir } from "node:os";
import { join } from "node:path";
import {
  assistantText,
  bearerMatches,
  normalizeChatRequest,
  pickQuotaSnapshot
} from "./core.mjs";

const secret = process.env.PENBOT_RELAY_TOKEN || "";
const host = process.env.PENBOT_RELAY_HOST || "0.0.0.0";
const port = Number(process.env.PENBOT_RELAY_PORT || 43117);
const bodyLimit = 4096;
const requestTimeoutMs = 45000;
function createCopilotClient() {
  return new CopilotClient({
    runtime: RuntimeConnection.forDefault({
      baseDirectory: process.env.PENBOT_COPILOT_HOME || join(homedir(), ".penbot-copilot"),
      sessionIdleTimeoutSeconds: 120
    }),
    mode: "empty",
    github: { useLoggedInUser: true }
  });
}
let client = createCopilotClient();
let inFlight = false;

if (Buffer.byteLength(secret) < 32) {
  console.error("PENBOT_RELAY_TOKEN must be at least 32 bytes.");
  process.exit(1);
}
if (!Number.isInteger(port) || port < 1 || port > 65535) {
  console.error("PENBOT_RELAY_PORT must be a valid TCP port.");
  process.exit(1);
}

function sendJson(response, status, data) {
  const output = JSON.stringify(data);
  response.writeHead(status, {
    "content-type": "application/json",
    "content-length": Buffer.byteLength(output),
    "cache-control": "no-store",
    "connection": "close"
  });
  response.end(output);
}

async function readJson(request) {
  let size = 0;
  const chunks = [];
  for await (const chunk of request) {
    size += chunk.length;
    if (size > bodyLimit) throw new Error("body_too_large");
    chunks.push(chunk);
  }
  return JSON.parse(Buffer.concat(chunks).toString("utf8"));
}

const server = createServer(async (request, response) => {
  if (request.method !== "POST" || request.url !== "/v1/chat/completions") {
    sendJson(response, 404, { error: { message: "not_found" } });
    return;
  }
  if (!bearerMatches(request.headers.authorization, secret)) {
    sendJson(response, 401, { error: { message: "unauthorized" } });
    return;
  }
  if (inFlight) {
    response.setHeader("retry-after", "2");
    sendJson(response, 429, { error: { message: "relay_busy" } });
    return;
  }
  if (request.headers["content-type"]?.split(";")[0].trim() !== "application/json") {
    sendJson(response, 415, { error: { message: "application_json_required" } });
    return;
  }

  inFlight = true;
  let session;
  let timedOut = false;
  let deadline;
  try {
    const body = await readJson(request);
    const { system, user } = normalizeChatRequest(body);
    session = await client.createSession({
      model: "auto",
      systemMessage: { mode: "replace", content: system },
      tools: { availableTools: [] }
    });
    const completion = session.sendAndWait({ prompt: user });
    const timeout = new Promise((_, reject) => {
      deadline = setTimeout(() => {
        timedOut = true;
        const stoppedClient = client;
        void stoppedClient.stop().catch(() => {}).finally(() => {
          if (client === stoppedClient) client = createCopilotClient();
          inFlight = false;
        });
        reject(new Error("request_timeout"));
      }, requestTimeoutMs);
    });
    const message = await Promise.race([completion, timeout]);
    const content = assistantText(message);
    let quota = null;
    try {
      quota = pickQuotaSnapshot(await client.rpc.account.getQuota({}));
    } catch {
      // Quota reporting is optional; do not turn a completed chat into a failure.
    }
    const result = {
      model: "auto",
      choices: [{ index: 0, message: { role: "assistant", content }, finish_reason: "stop" }]
    };
    if (quota) Object.assign(result, quota);
    const inputTokens = message?.data?.usage?.inputTokens ?? message?.data?.usage?.promptTokens;
    const outputTokens = message?.data?.usage?.outputTokens ?? message?.data?.usage?.completionTokens;
    if (Number.isFinite(inputTokens) && Number.isFinite(outputTokens)) {
      result.usage = { prompt_tokens: inputTokens, completion_tokens: outputTokens };
    }
    if (!response.destroyed) sendJson(response, 200, result);
  } catch (error) {
    const message = timedOut ? "request_timeout" :
      error?.message === "body_too_large" ? "request_too_large" :
        error?.message === "invalid_request" ? "invalid_request" : "copilot_request_failed";
    if (!response.destroyed) sendJson(response, timedOut ? 504 : 502, { error: { message } });
  } finally {
    if (deadline) clearTimeout(deadline);
    void session?.disconnect().catch(() => {});
    if (!timedOut) inFlight = false;
  }
});

server.maxHeadersCount = 20;
server.headersTimeout = 5000;
server.requestTimeout = requestTimeoutMs;
server.keepAliveTimeout = 1000;
server.listen(port, host, () => {
  console.log(`PenBot Copilot SDK relay listening on ${host}:${port}`);
});

async function shutdown() {
  server.close();
  await client.stop().catch(() => {});
}
process.on("SIGINT", shutdown);
process.on("SIGTERM", shutdown);
