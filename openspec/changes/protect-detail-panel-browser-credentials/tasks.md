## 1. Passive browsing context

- [x] 1.1 Limit browser locations and fallback titles before sending snapshots and test hidden tabs, HTTP(S) credentials and opaque addresses.
- [x] 1.2 Enforce the limit when accepting and restoring snapshots. Test the panel tool and update the API contract.
- [x] 1.3 Verify integrated Web and native behavior and record the release decision.

A hidden browser tab exposed a synthetic login code before the change. The Web tests now verify the outgoing snapshot. Sixteen Windows native panel tests passed, including HTTP admission, persisted metadata, history restoration and tool output. The integrated Web suite and production build passed. The stable release is on hold.
