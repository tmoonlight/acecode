# Preserve work during presentation saves

## Why

Saving a presentation currently truncates an existing sibling with the same name and a `.tmp` suffix. The editor also disposes of drafts during cache eviction even when saving them failed. Both can destroy user work during normal use.

## What Changes

- Give each write its own staging file, check the complete write and publish new presentations only if the requested name is still available.
- Keep a draft available after a failed save or merge conflict. Apply the idle cache limit to documents that can safely be released.

## Capabilities

### New Capabilities

- `presentation-save-integrity` covers preserving neighboring files, concurrently created presentations and unsaved drafts.

## Impact

The desktop slides API and the presentation tool share the native writer. The Web editor owns the draft cache. Both paths need regression coverage.
