## ADDED Requirements

### Requirement: Independent file tabs in the details panel

The details panel SHALL create additional file tabs on explicit New Tab → Files, reuse the current file tab for ordinary file navigation and preserve other tabs and drafts.

#### Scenario: Navigate in place
- **WHEN** the user picks another unopened file in the right file list
- **THEN** the current file tab changes its file and title in place without increasing the tab count
- **AND** cancelling a save prompt leaves the original draft and selection intact

#### Scenario: Compare two files
- **WHEN** the user edits one file, selects New Tab → Files, opens another and returns to the first
- **THEN** both filenames remain in the strip and the first draft is intact
- **AND** closing a dirty file still requires a save or discard decision

#### Scenario: Distinct locations
- **WHEN** the user opens files with the same basename in different directories in two explicitly created tabs
- **THEN** they have separate tabs and independent editing state
- **AND** opening one again selects its existing tab

### Requirement: Compact detail tab states

The tab strip SHALL size tabs to their titles within available space and expose a close cross only on the selected tab.

#### Scenario: Hover and activate
- **WHEN** the user hovers over an inactive tab
- **THEN** the transparent tab gets a subtle background without a close cross
- **WHEN** the user selects it
- **THEN** it shows a rounded surface with a fine border, light shadow and close cross
- **AND** the previous tab loses its cross and any unsaved indicator remains visible
