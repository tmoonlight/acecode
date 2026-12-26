## Context

The existing router fans out to RSS and a regional backend. The domestic backend fans out again. The reader already handles redirects, proxies and optional desktop pages.

## Goals / Non-Goals

Keep the same search arguments and page text cap. Use only one extra URL tool, no extra prompt instructions, and no background checks. Exa and social sites are outside this change.

## Decisions

- Preserve preformatted spans before paragraph cleanup and reject high-confidence challenge or login pages on both paths.
- Use the public HTTP transport for direct links, check each redirect and direct connection destination, and keep arbitrary input out of the signed-in browser. Route recognized GitHub links to fixed read-only REST endpoints with a shared deadline and bounded excerpts.
- Keep transient health in the runtime, isolate each provider and skip paused sources before fan-out. Explicit checks use a fixed public query and report to the user. Never treat cancellation, proxy sign-in or early fan-out shutdown as provider failure.
- Carry 360 verification with the request. Keep user interaction rules unchanged.

## Risks / Trade-offs

Authenticated pages and JS-only links may require explicit browser use. A configured proxy controls remote DNS. Public GitHub requests have anonymous quotas. Compare serialized tool tokens and cap results to limit model context.

## Context measurement

Compared the web tool definitions at `0bc1644` with the two registered definitions after this change. The counts use compact JSON and `o200k_base`. They exclude the provider's internal framing, other tools, conversation history and model-generated call arguments.

| Request portion | Before | After | Delta |
| --- | ---: | ---: | ---: |
| Chat Completions tools array | 212 | 168 | −44 |
| Responses tools and automatic allowed tool choice | 242 | 209 | −33 |

No new system prompt text is needed. A plain search still defaults to zero pages. The text returned by web_fetch in live samples used 36 tokens for example.com, 426 for Panniantong/Agent-Reach issue 336, and 874 for the nlohmann/json repository. These samples vary with the source. The page budget is in Unicode code points, not tokens.
