## Purpose

Keep scrolling responsive in the embedded Linux browser while preserving desktop click handling.

## ADDED Requirements

### Requirement: Wheel input reaches Chromium directly
The Linux desktop container SHALL intercept only buttons 1 through 3 for click handling.

#### Scenario: Wheel movement
- **WHEN** X11 or XWayland delivers wheel buttons 4 through 7
- **THEN** the embedded browser receives them without a synchronous container grab

#### Scenario: Ordinary clicks
- **WHEN** a user presses the left, middle or right button
- **THEN** the container receives the press before the browser as before

### Requirement: Isolated header preparation
Configuration SHALL preserve the dependency source tree and reject an unknown button grab.

#### Scenario: Read-only dependency
- **WHEN** two builds configure from the same read-only pinned headers
- **THEN** each build gets an independent fixed copy and the originals remain unchanged

#### Scenario: Unexpected source
- **WHEN** the expected grab is missing and the known fix is absent
- **THEN** configuration fails with a diagnostic identifying the affected header
