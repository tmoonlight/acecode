## ADDED Requirements

### Requirement: One automatic mode

ACECode SHALL offer only one automatic mode, named `auto`, and accept `auto-review`, `accept-edits` and `acceptEdits` as aliases.

#### Scenario: Loading an older session

- **WHEN** a client loads or selects `auto-review`
- **THEN** the selected mode and subsequent serialization use `auto` with no duplicate menu entry

### Requirement: Review only when a sandbox is available

Auto SHALL retain its existing rules and add AI review only for eligible pending approvals with an active and usable session sandbox.

#### Scenario: No sandbox

- **WHEN** configuration or session disables the sandbox, the backend is unavailable, or command sandbox preparation failed
- **THEN** Auto preserves its original confirmation and unattended behavior without requesting AI review

#### Scenario: Sandboxed Auto

- **WHEN** the sandbox is active
- **THEN** existing allow, forbid, hook and human-only decisions take precedence, and only remaining pending calls use the reviewer
- **AND** an approval applies once, a block prevents execution, and a missing verdict asks the user or denies if unattended

#### Scenario: Switching in a session

- **WHEN** the effective review state changes
- **THEN** future model requests and tool checks reflect that change without changing the permission mode
