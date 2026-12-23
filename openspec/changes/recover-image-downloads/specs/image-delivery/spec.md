## ADDED Requirements

### Requirement: Image delivery is recoverable without resubmission
The client SHALL default to 600000 ms for submission and automatic downloads together, preserve explicit timeout overrides and issue at most one generation POST per operation.

#### Scenario: Edited image download breaks
- **WHEN** an accepted edit returns a receipt and the download is interrupted
- **THEN** only authenticated GETs for that operation may repeat
- **AND** a successful download is materialized as a normal image attachment

#### Scenario: Unknown outcome or expired result
- **WHEN** a submitted operation cannot be retrieved
- **THEN** a retry in that turn MUST NOT cause a fresh generation charge

#### Scenario: Compatible inline upstream
- **WHEN** an upstream sends a complete inline image instead of a receipt
- **THEN** use it without any additional network requests

#### Scenario: Cancellation
- **WHEN** the user cancels
- **THEN** no further download attempts are scheduled
