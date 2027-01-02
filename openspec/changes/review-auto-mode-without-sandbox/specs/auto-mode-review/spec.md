## ADDED Requirements

### Requirement: Auto mode reviews pending calls regardless of the sandbox

In Auto mode, ACECode SHALL send every eligible pending approval to the reviewer model whether the session sandbox is enabled, disabled, unavailable, or failed to prepare for that command. The sandbox state SHALL only change the boundary in which an approved call runs.

#### Scenario: Unknown command without a sandbox

- **WHEN** the sandbox is off and the model runs a command that is neither known safe nor covered by a rule
- **THEN** the reviewer is asked first and is told the command runs with full access and no sandbox
- **AND** an approval runs it once without a prompt, and a block returns the reason without running it

#### Scenario: No verdict without a sandbox

- **WHEN** the sandbox is off and the reviewer fails, times out, or gives an unreadable answer
- **THEN** an attended session asks the user, and a headless or unattended goal session denies the call

#### Scenario: Unattended goal without a sandbox

- **WHEN** the sandbox is off and an active goal reaches a call that needs approval
- **THEN** the reviewer decides instead of an automatic approval, and no prompt is shown

#### Scenario: Calls the reviewer cannot decide

- **WHEN** the sandbox is off and a call matches a prompt rule, a configured deny rule, a dangerous path, or a plan mode transition
- **THEN** the user confirms it without a review, or it is denied when nobody can be asked

#### Scenario: Toggling the sandbox

- **WHEN** the user turns the session sandbox on or off in Auto mode
- **THEN** the permission mode, the review, and the guidance given to the main model stay in effect
