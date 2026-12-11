## Context

Browser tabs may point to an authenticated URL even while the user is talking about another tab. The page ID is sufficient for explicit browser inspection.

## Decisions

- Keep only the HTTP(S) origin in passive context. Omit the URL for opaque and local schemes. Suppress address-derived titles and treat ordinary descriptive titles as untrusted text.
- Apply the rule before building the Web request and at the daemon when accepting a snapshot. Reuse normalization when restoring the panel tracker's state from persisted metadata.

## Trade-offs

Distinguishing pages on the same site uses the page ID or descriptive title. Access to the actual page remains an explicit browser tool operation.
