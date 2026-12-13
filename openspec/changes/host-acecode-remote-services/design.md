## Context

The CDN change deliberately left service selection on the IIS host. Its feedback policy accepts hyphens while the current client sends underscores. The live standalone workshop already has separate review, publication and download logic. The official host runs Caddy and ASP.NET Core 10 on Linux arm64 with limited free space.

## Goals / Non-Goals

Keep the client multipart fields, plugin and theme contracts, and current custom server support. Leave updater delivery, historical IIS data and existing company workshop deployments untouched. No automatic collection or new client release.

## Decisions

- Version the public server under services/acecode-remote. Reuse the live standalone workshop source and web assets, mount under /workshop/ and scope admin cookies and resource URLs to that path. Direct hosting avoids a dependency on a second public HTTP origin. Require moderation on this host.
- Use a single client service selection policy for the official aliases. For those bases the catalog lives under /themes/, the workshop under /workshop/ and the upload endpoint at /feedback/. Keep POST compatibility at /aupdate/ and for feedback clients posting to the root. This supersedes the interim exception in serve-updates-via-acecode-cdn.
- Run one unprivileged loopback process. Route only these paths via Caddy. Separate public built-in themes, approved marketplace data and private archives. Validate and atomically store ZIPs outside public roots. Cap disk use and concurrent uploads, and decline new writes on low space.
- Import only approved package files verified against their existing records. Use a fresh administrator secret. Retain old services independently for older clients.

## Risks / Trade-offs

- Anonymous submissions can fill a small volume. Use bounded storage, reserved space and rejection on exhaustion. Operators can move private archives offline.
- Uploads may contain personal data. Keep diagnostics off the CDN, exclude content from logs and use synthetic verification only.
- A separate workshop deployment has independent moderation state. The initial copy preserves prior public versions. Future submissions belong to their respective deployments.

## Migration Plan

Build locally, test on loopback and publish a versioned service bundle. Verify the new process locally on the server, back up and validate the Caddy configuration, then reload. Verify public manifests, packages and synthetic feedback storage. On failure restore only the new routing and service, retaining private state.

## Verification

On 2026-12-13 the Windows Release build passed 139 targeted GoogleTests, the web suite and production build. A fresh daemon sent a synthetic feedback message to a local instance. The resulting ZIP passed CRC checks and contained the isolated daemon log and feedback metadata. Local tests covered duplicate names, malformed and oversized uploads, rate limits, foreign origins and approval and withdrawal.

After deployment authorization, version `20261213-d1e74e1527` was installed on 195. The systemd unit is enabled and listens only on 127.0.0.1:17777. Caddy validated and hot-reloaded with the original configuration backed up at `/root/Caddyfile.before-acecode-remote-20261213-d1e74e1527`. The private state directory and archive modes were 0700 and 0600. A synthetic 188-byte ZIP submitted via HTTPS returned 201 and matched its stored SHA-256. Public GET requests for the file returned 404. The synthetic archive was removed.

Both loopback and HTTPS checks verified six plugins, four approved versions of one workshop theme and two built-in themes against their catalog hashes. Chrome rendered both workshop tabs. A fresh Windows daemon using its default configuration resolved the six plugins, the two built-ins and the latest workshop version 1.0.4. The root and alias update manifests matched, the homepage and downloads returned 200 and the versioned ZIP and customer redirects retained their destinations. No client release was published and no historical feedback was migrated.
