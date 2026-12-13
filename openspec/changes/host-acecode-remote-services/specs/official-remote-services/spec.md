## Purpose

Provide official ACECode clients with HTTPS access to moderated extensions and a private destination for user-submitted diagnostic archives.

## ADDED Requirements

### Requirement: Official service selection
Clients SHALL use acecode.cc over HTTPS for the official theme catalog, workshop and feedback. Custom deployments SHALL retain their update base for feedback and themes and their port offset for the workshop.

#### Scenario: Official configuration
- **WHEN** the configured base is the official root, its /aupdate/ alias or the previous official HTTP default
- **THEN** both terminal and desktop feedback use https://acecode.cc/feedback/ and marketplace requests use https://acecode.cc/workshop/ with built-in themes under https://acecode.cc/themes/

#### Scenario: Custom deployment
- **WHEN** the configured base is http://host:7777/aupdate/
- **THEN** the client sends feedback to that base, reads its themes/ and opens http://host:17777/ for the workshop

### Requirement: Private diagnostics
The remote service SHALL accept bounded multipart diagnostic ZIPs from ACECode, keep them private and return success only after storage.

#### Scenario: Client sends diagnostics
- **WHEN** the file and filename match, use the current underscore or previous hyphen convention and identify a valid ZIP of at most 64 MiB
- **THEN** the server stores the archive without overwriting earlier uploads or extracting it and returns HTTP 201 and JSON success

#### Scenario: Rejected submission
- **WHEN** an archive is malformed, has a mismatched name, exceeds limits or cannot be stored safely
- **THEN** the service returns a non-success response without publishing or retaining a partial archive

#### Scenario: Private files
- **WHEN** a visitor requests a feedback archive or administration credentials
- **THEN** the server never serves those files

### Requirement: Marketplace publication
The official service SHALL expose public theme and plugin catalogs and download resources under the official domain while restricting publication to approved packages.

#### Scenario: Public catalog
- **WHEN** a user opens the workshop or the client reads its catalogs
- **THEN** links, thumbnails and packages resolve under the correct HTTPS path and match the advertised hashes

#### Scenario: New submission
- **WHEN** a visitor uploads a valid new package
- **THEN** it remains private until an authenticated administrator approves it
