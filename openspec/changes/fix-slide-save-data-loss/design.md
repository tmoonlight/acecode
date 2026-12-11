# Presentation save integrity

## Context

The editor and the agent both use the native presentation writer. The Web document cache releases its last reference after an idle timeout or under cache pressure. The editor stores its dirty flag separately from the promise returned by save.

## Goals

Preserve existing files and recoverable edits during ordinary saves, file locks, conflicting writes and cache eviction.

## Decisions

- Reserve a unique staging file in the target directory and check that all bytes reached the file before installing it. Replace existing documents atomically. Install a newly created document with an atomic operation that fails if the target already exists.
- Dispose of idle editors only after saving settles and their state is clean. Retain editors with errors or conflicts for recovery. A serialization error must restore the dirty flag.

## Trade-offs

Unresolved drafts consume memory until the user retries or resolves them. Recovery applies during the running editor session.
