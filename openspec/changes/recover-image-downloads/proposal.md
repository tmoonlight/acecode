## Why

A synchronous image can settle successfully before its response reaches ACECode. Losing the body at 180 seconds currently looks like a generation failure and can trigger another billable call.

## What Changes

- Default to 600 seconds while respecting saved user overrides.
- Request recoverable delivery on compatible image endpoints. Only fetch the existing result after submission. Protect the current user turn from a second charge on uncertain delivery.
- Distinguish incomplete transport, rejected requests and missing results.

## Capabilities

### New Capabilities

- `image-delivery` covers same-operation download recovery.

### Modified Capabilities

## Impact

The shared image HTTP client serves the tool and settings test. ACEProxy adds opt-in receipt delivery to synchronous routes. Existing inline providers remain usable.
