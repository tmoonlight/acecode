## Context

The existing desk protocol authorizes an open session and returns connection-local handles. The mobile apps already fetch outputs and display review rows.

## Goals / Non-Goals

Let both clients browse the session worktree and inspect changes. File mutation and Git writes are outside this change.

## Decisions

Use a bounded server-side name/path search, keeping tree expansion lazy. Return an echoed query and scope so older peers cannot silently supply unrelated results. Use the same Git comparison for list and patch. Compare branch commits from the common ancestor with the default branch. Use the latest review row locally. The clock menu lists files recently opened in the current sheet. Reuse existing transfer and preview facilities.

## Risks / Trade-offs

Large trees and patches can be partial and must be marked. Reconnect invalidates handles. Keep history in the open sheet, discard stale responses, and never resolve arbitrary client paths for downloads.
