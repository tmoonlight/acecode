## ADDED Requirements

### Requirement: Transcript file links choose an available viewer
Desktop and desktop webapp compatibility mode SHALL resolve transcript file links in the session working directory and reveal unsupported files in the system file manager before mutating Details.

#### Scenario: Unsupported file
- **WHEN** a user activates a link to an unsupported binary or a file over the applicable preview limit from a message, summary or side chat
- **THEN** the file manager receives the absolute file path once
- **AND** the current tab, draft and panel visibility stay unchanged

#### Scenario: Previewable file
- **WHEN** the target is readable text, a supported image, PDF or modern Office document
- **THEN** Details opens it with the original line target when supplied

#### Scenario: Other actions and failures
- **WHEN** the target is a directory, the browser has no native integration, or the preview check fails for a missing file, permissions or network reasons
- **THEN** existing navigation and error handling continue without launching the file manager

#### Scenario: Late response
- **WHEN** another link or session supersedes a pending check
- **THEN** the old result cannot navigate or reveal a file

### Requirement: Preview eligibility checks
The authenticated preview read endpoints SHALL support check_only=1 to check file type and size without returning file content.

#### Scenario: Supported file
- **WHEN** a file passes the requested preview route's preliminary checks
- **THEN** the check returns 204 without a body and a normal read still returns the preview content

#### Scenario: Unsupported file or missing target
- **WHEN** the same preliminary validation would reject a normal read
- **THEN** the check preserves the corresponding status and structured error
