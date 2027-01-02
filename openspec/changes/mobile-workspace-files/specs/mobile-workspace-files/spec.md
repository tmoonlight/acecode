## Purpose

Allow a trusted phone to browse files and inspect changes in the active session's working directory without granting new write permissions.

## ADDED Requirements

### Requirement: Browse the active workspace
The phone SHALL open Files and Changes in one sheet with two distinct starting tabs and retain the directory state during search and preview.
#### Scenario: Search a collapsed directory
- **WHEN** a user types a matching filename without opening its parent
- **THEN** results include its relative path and clearing the search restores the expanded tree
#### Scenario: Read a file
- **WHEN** a user selects a source file
- **THEN** the phone shows numbered, wrapped text, offers sharing and allows returning to the same list
#### Scenario: Restrict access
- **WHEN** the user searches a session in a linked worktree
- **THEN** results are limited to that tree, use opaque file identifiers and exclude links outside it

### Requirement: Review changes
The phone SHALL distinguish unstaged, staged, uncommitted, branch and last-turn changes, expose refresh and distinguish failures from an empty scope.
#### Scenario: Staged and unstaged edits to one file
- **WHEN** a user switches between staged and unstaged
- **THEN** each listing and patch reflects only the selected comparison
#### Scenario: Older host
- **WHEN** a host cannot distinguish staging scopes
- **THEN** its combined changes are identified as uncommitted
