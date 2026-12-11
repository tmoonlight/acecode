## Why

The new detail panel context copies browser locations into each chat message. A sign-in redirect, capability link or data URL can carry credentials or file contents in the location.

## What Changes

Store the HTTP(S) origin, page identifier and descriptive title in passive panel snapshots. Ignore opaque URL contents and address-derived titles. Enforce the same limit when reading older snapshot metadata.

## Capabilities

### New Capabilities

- `detail-panel-browser-privacy` covers browser location data in automatically recorded panel metadata.

## Impact

The Web snapshot builder, daemon input normalization, restored session state and panel read tool share this guarantee.
