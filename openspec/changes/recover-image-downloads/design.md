## Context

Both multipart edits and JSON generation return large Base64 bodies. A successful status can coexist with a curl error. The separate Image Studio queue does not use the wallet route.

## Goals / Non-Goals

One billable submission per generation, a bounded retry of read-only downloads, no token or image logging. Old transactions have no retained bytes.

## Decisions

Use a fresh operation UUID for the POST, request a receipt, accept legacy inline data, and construct authenticated GETs only under the same base URL. Disable redirects and never replay a POST. Preserve transport failures even after response headers. Abandon individual HTTP calls with owned inputs and check cancellation before each retry. After uncertain delivery guard the same session turn against model-driven resubmission, including rewritten prompts.

## Risks / Trade-offs

A bounded server cache may expire or disappear on restart. A missing result is terminal for automatic generation. Existing providers without receipts can report uncertainty but cannot offer recovery.

## Migration Plan

Deploy compatible server support first, then rebuild the desktop daemon. Rollback leaves old inline responses available.
