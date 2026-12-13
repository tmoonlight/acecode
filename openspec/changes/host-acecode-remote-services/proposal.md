## Why

The release manifest moved to acecode.cc, but official clients still send diagnostic archives and fetch executable plugins over the old HTTP service. The HTTPS host serves neither the workshop nor feedback.

## What Changes

- Run a dedicated remote service behind acecode.cc for private feedback and the moderated plugin and theme workshop. Serve the built-in theme catalog alongside them.
- Route official clients to HTTPS, including installations with the previous official default saved explicitly. Preserve custom deployments and existing release delivery.
- Accept both generations of feedback filenames and verify deployment with synthetic data.

## Capabilities

### New Capabilities
- `official-remote-services` covers diagnostic intake, marketplace publication and official endpoint selection.

### Modified Capabilities

None. The existing self-upgrade distribution change continues to own the manifest and archive routes.

## Impact

ACECode configuration, daemon, TUI, workshop links, deployment, operations documentation and tests. No release, customer endpoint change, or transfer of historical feedback or admin credentials.
