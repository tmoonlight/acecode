## Purpose

Make public web evidence useful for programming tasks with predictable output size and independently recoverable search providers.

## ADDED Requirements

### Requirement: Preserve usable evidence
The reader SHALL preserve preformatted code and exclude verification and login-only responses.

#### Scenario: Technical page
- **WHEN** a code example contains repeated indented lines
- **THEN** indentation and repetitions survive within the page budget

#### Scenario: Access denied
- **WHEN** a login or challenge page is recognized
- **THEN** it does not count as a successful read

### Requirement: Read a single public link
When web search is enabled the registry SHALL expose a read-only web_fetch tool with one URL argument.

#### Scenario: GitHub discussion
- **WHEN** the URL points to a public GitHub issue or pull request
- **THEN** return bounded discussion and status with explicit partial coverage

#### Scenario: Blocked destination
- **WHEN** the target or redirect is a non-public address
- **THEN** do not read it or open a browser for it

### Requirement: Independent search health
The router SHALL keep usable partial results, report regional search failure with empty RSS consistently and cool down individual failing sources.

#### Scenario: Temporary outage
- **WHEN** one source is rate limited
- **THEN** skip it until recovery and allow the other sources to keep working

#### Scenario: Inspect sources
- **WHEN** the user checks status
- **THEN** show local health without issuing searches unless explicitly probed
