# PenBot GitHub Copilot SDK relay

This LAN host service is the **GitHub Copilot (SDK relay)** adapter used by PenBot. It uses the official `@microsoft/copilot-sdk` package (2.0.8), not a direct or unofficial Copilot REST endpoint. The SDK's bundled runtime is used by default; the host must have Copilot access authenticated with its supported local sign-in (`copilot login` or GitHub CLI credentials). The account's Copilot entitlement is never sent to or stored by the ESP32.

The relay runs the SDK in `mode: "empty"` and exposes no filesystem, terminal, or agent tools. It has a separate, minimum-32-byte `PENBOT_RELAY_TOKEN` shared secret, accepts only the chat-completions route, limits JSON requests to 4 KiB, allows one active completion, and stops its SDK runtime after a 45-second request deadline.
Copilot runtime state is kept in `~/.penbot-copilot` by default; set `PENBOT_COPILOT_HOME` to choose another private host directory.

## Run on a trusted LAN host

Requirements: Node.js `^20.19.0` or `>=22.12.0`; a GitHub Copilot subscription/entitlement authorized for the host's signed-in user; and firewall rules permitting access only from the robot/trusted LAN. Do not port-forward this service to the public Internet.

```powershell
cd services\copilot-relay
npm install
$env:PENBOT_RELAY_TOKEN = "<generate-a-random-32-byte-or-longer-secret>"
$env:PENBOT_RELAY_HOST = "0.0.0.0"
$env:PENBOT_RELAY_PORT = "43117"
npm start
```

For example, generate a secret with Node's `crypto.randomBytes(32).toString("hex")`; keep it private. The relay does not print it. Configure PenBot with `http://<LAN-host-IP>:43117/v1`, model `auto`, and the same relay token. The relay reports an SDK `quotaSnapshots` value (preferring `premium_interactions`, then `chat/completions`) only when available; the percentage is Copilot request entitlement usage, **not token usage**. SDK response token counts are passed through only when supplied.

Run focused relay logic tests with `npm test`. No GitHub token is logged or returned to the device.
