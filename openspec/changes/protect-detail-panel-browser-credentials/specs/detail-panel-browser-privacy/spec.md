## Purpose

Limit browser navigation data copied into a chat's passive detail panel context.

## ADDED Requirements

### Requirement: Passive snapshots protect browser credentials

Automatic panel snapshots SHALL retain at most the HTTP(S) origin of a location. Titles derived from the address SHALL be omitted. The same restrictions SHALL apply to restored snapshots made available to tools.

#### Scenario: A tab is on a login callback
- **WHEN** a browser page is included in a chat snapshot with URL credentials, a path, a query, or a fragment
- **THEN** the page ID remains available and none of these URL components is recorded or returned by the panel tool

#### Scenario: A tab contains a data URL
- **WHEN** the browser is showing opaque data and its title repeats the location
- **THEN** neither the URL nor its fallback title appears in the snapshot
