## MODIFIED Requirements

### Requirement: Update service is configurable
The system SHALL load self-upgrade configuration from `upgrade.base_url` and SHALL default to `https://acecode.cc/` when the field is absent.

#### Scenario: Default update service is used
- **WHEN** no update service is specified
- **THEN** the updater fetches `https://acecode.cc/aceupdate.json` and the official ancillary services keep their existing endpoints

#### Scenario: Custom update service is used
- **WHEN** a custom service is specified by configuration, environment or command line
- **THEN** the updater respects the chosen service and existing override precedence

#### Scenario: Base URL missing trailing slash
- **WHEN** `upgrade.base_url` is `https://updates.example.test/ace`
- **THEN** the updater treats it as `https://updates.example.test/ace/` when resolving manifest and package paths

#### Scenario: Invalid base URL is rejected
- **WHEN** `upgrade.base_url` is empty or uses a scheme other than `http` or `https`
- **THEN** the updater exits with an error before making a network request

## ADDED Requirements

### Requirement: Official self-update distribution
The official service SHALL publish a schema 1 manifest for stable releases with versioned relative ZIP paths, platform targets, sizes and SHA-256 digests from GitHub Releases. Web downloads SHALL retain the complete catalog.

#### Scenario: Current and older clients resolve packages
- **WHEN** a client uses the root or /aupdate/ base on acecode.cc
- **THEN** both bases serve the same manifest and resolve each version to its corresponding Bunny CDN asset including historical Windows ZIPs

#### Scenario: Publish a stable release
- **WHEN** the latest stable release lacks a valid Windows, macOS or Linux updater package for x64 or arm64
- **THEN** publication fails before replacing the deployed manifest

#### Scenario: Separate browser downloads
- **WHEN** the release includes setup executables, PKGs, tarballs or prereleases
- **THEN** those remain available to the website and never qualify as self-update packages
