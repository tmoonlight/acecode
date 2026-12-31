# Design

## Context

/swarm already stores session state. The request builder has per-turn policy and on-demand context sections. Automatic approval uses a tool-free provider but excludes ordinary tool outputs.

## Goals / Non-Goals

Keep the choice independent of the main model. Support saved profiles that can chat without tools. Leave provider-native server tools, child inheritance and Codex app-server integration out of this change.

## Decisions

- Keep only a profile reference and text scope in session metadata. Resolve the saved choice at turn start. Missing or incompatible profiles disable consultation without substituting another provider.
- A regular serialized advisor tool lets the main model choose when to ask. Give the model guidance before major decisions, on repeated errors and before completing complex work. Use the normal tool lifecycle for events, history and permissions.
- Capture the current model-facing context, including recent tool evidence, as quoted text for a separate, cancellable, tool-free request. Omit private reasoning, binary payloads and connection secrets. Compact mode bounds text, full mode uses the active text window. Keep guidance advisory and separate usage from main model consumption.
- Limit to three requests per turn. Reject tool calls in advice. Report unavailable on errors and preserve cancellation.

## Risks / Trade-offs

- Cross-provider data sharing → show scope and cost in the picker, keep off by default.
- Slow model → bound the wait and let an interruption cancel it. A late answer cannot write to the session.
- Previous configuration → missing fields mean off. Rollback ignores optional metadata.

## Activation feedback

Save successful changes as transcript-only notices before broadcasting them. A task created by a direct command may load history after the live event. The same record covers initial load, live delivery and resume. Keep status queries transient and preserve the selected text scope in the picker. No extra user turn or model request is needed.

## Account models

Resolve advisor names against saved profiles and the current account catalog in the same order as session model resolution. Keep only the name in session metadata and resolve again for each consultation, so a removed account model becomes unavailable without falling back to another provider.
