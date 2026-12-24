## MODIFIED Requirements

### Requirement: Provide a Curated Default Skill Bundle

ACECode SHALL ship the curated global skills listed in the seed manifest, including the ACECode maintenance skill with its instructions, metadata, PowerShell helpers and offline tests.

#### Scenario: Seed bundle is enumerated

- **WHEN** ACECode enumerates the bundled default skills
- **THEN** the registry matches the manifest and includes `acecode-release` exactly once alongside the existing skills

#### Scenario: Install on another computer

- **WHEN** a fresh or older profile without the skill starts ACECode
- **THEN** the skill and its helpers are available locally without a developer-specific directory or credentials
- **AND** an existing customized skill directory is preserved

#### Scenario: Commit without publishing

- **WHEN** a maintainer requests a commit or push in the ACECode repository without requesting a release
- **THEN** the skill limits the workflow to the requested Git operations and verification
- **AND** it requires no update server, version bump, tag or release
