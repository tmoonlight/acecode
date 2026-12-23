## ADDED Requirements

### Requirement: Default first-party client marker
ACECode SHALL send a static X-ACE-Client header on first-party model requests unless explicitly configured.

#### Scenario: Inference without a session
- **WHEN** ACECode submits a model request to either ACEModel endpoint without a session
- **THEN** X-ACE-Client has value ACECode regardless of streaming or protocol

#### Scenario: Explicit header or external provider
- **WHEN** the header is configured in any case or a third-party provider is used
- **THEN** the configured headers are preserved without adding a marker
