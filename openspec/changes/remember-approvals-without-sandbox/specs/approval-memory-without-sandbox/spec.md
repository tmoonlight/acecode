## ADDED Requirements

### Requirement: Approvals given without a sandbox are remembered

ACECode SHALL honour session and permanent command approvals while the user has turned the sandbox off, without extending them to dangerous commands.

#### Scenario: Allow for this session

- **WHEN** there is no sandbox and the user allows a command prefix for the session
- **THEN** later commands with that prefix run without a prompt or a review in that session, with full access
- **AND** turning the sandbox on or off clears the approval

#### Scenario: Always allow

- **WHEN** the user has turned the sandbox off and always allows a command prefix
- **THEN** the rule is stored in `default.sandboxed.rules` and applies in later sessions
- **AND** the command runs inside the sandbox again once the sandbox is back on

#### Scenario: Dangerous form of a remembered prefix

- **WHEN** `git push` was allowed and the model runs `git push --force`
- **THEN** it still needs approval, which Auto mode sends to the reviewer first

#### Scenario: Rules the user did not write

- **WHEN** only a project rule allows the command and there is no sandbox
- **THEN** the command still needs approval

#### Scenario: Sandbox enabled but unavailable

- **WHEN** the sandbox is enabled and its backend is unavailable or failed to prepare
- **THEN** approvals given inside the sandbox and rules from `default.sandboxed.rules` still need approval
