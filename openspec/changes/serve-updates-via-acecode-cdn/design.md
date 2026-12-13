## Context

The updater appends aceupdate.json and resolves safe relative package files. It requires a target for every entry and selects by semantic version. Web downloads include installers, archives and prereleases. Windows ZIP names repeat between tags. Feedback, theme and plugin endpoints currently derive from upgrade.base_url.

## Goals / Non-Goals

Serve released clients and preserve browser download types, custom servers, rollback, hash validation and existing ancillary services. Keep the mirror and the auto-update preference intact. Do not release a new client version.

## Decisions

- acecode-site builds data/aceupdate.json for web consumers from its existing raw snapshot and a compact schema 1 aceupdate.json for self-update. Only stable, exact allowlisted release ZIPs qualify. Require all six targets on the latest stable release. Keep publication dates and notes.
- Use vX.Y.Z/asset relative paths. Caddy handles GET/HEAD on the official domain for exact update ZIP patterns via a fixed Bunny HTTPS redirect, with /aupdate/ aliases. Preserve path checks and SHA-256 validation in released clients.
- The default URL is https://acecode.cc/. Explicit URLs and environment/command options retain precedence. For official update URLs only, resolve feedback and workshop services through their prior endpoint. Custom servers retain their existing behavior.
- Verify the versioned paths before enabling the new manifest. Verify the browser catalog, installer and update hashes through production. Retain the original Caddy configuration for rollback.

## Risks / Trade-offs

A partially published release or stale CDN cache could advertise unreachable files. Fail generation for an incomplete latest release and verify both generated catalogs in release synchronization. Old binaries with no explicit override keep their compiled default until upgraded. Revert site publication and only the scoped routing changes if validation fails.

## Verification

On 2026-12-13, [site commit a35b7d6](https://github.com/tmoonlight/acecode-site/commit/a35b7d6d7f2a05a25dda9ecc95bbb53ad14bd53e) passed [Pages deployment](https://github.com/tmoonlight/acecode-site/actions/runs/49072315033). Caddy validated and reloaded on 195. After a targeted cache refresh, both public manifest paths matched the build byte for byte. The full download catalog retained 136 releases and 1,761 assets.

All six v1.0.49 update archives, the Windows x64 installer and the previous Windows x64 ZIP matched the catalog sizes and SHA-256 digests. An isolated Windows x64 portable v1.0.48 client upgraded through https://acecode.cc/ to v1.0.49 and reported up to date on the next check. Other platforms received download and integrity checks only.

The client passed 147 targeted GoogleTests with a temporary profile, the web test suite and production build. The default change takes effect in builds containing this change. No release tag or installed client was changed.
