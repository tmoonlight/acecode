## Why

The website catalog lists manual downloads without the platform targets required by released clients. The current default points to a separate HTTP mirror. A user setting the official HTTPS site gets an invalid manifest.

## What Changes

- Default self-update to https://acecode.cc/ and retain explicit overrides.
- Derive the client manifest and full browser catalog from one release snapshot in acecode-site. Route versioned package paths through Bunny to GitHub Releases.
- Preserve existing feedback, theme and plugin services and the legacy update mirror.

## Capabilities

### New Capabilities

### Modified Capabilities

- `self-upgrade` changes the default host and specifies the public update manifest and versioned package paths.

## Impact

ACECode config and service selection, website build and validation, public Caddy routes on 195. Existing clients can use the new endpoints with no binary changes. No client release or automatic installation is requested.
