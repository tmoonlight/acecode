## Purpose

Preserve user documents and recoverable changes when saving or creating presentations from the editor and agent tools.

## ADDED Requirements

### Requirement: Preserve unrelated files during save

The writer SHALL stage each write exclusively and SHALL install the complete presentation atomically.

#### Scenario: A sibling file already exists
- **WHEN** a user saves a presentation beside an existing file with the presentation's name and a .tmp suffix
- **THEN** the sibling retains its contents on both successful and failed saves

#### Scenario: A competing writer creates the destination
- **WHEN** another process creates the destination during presentation creation
- **THEN** the creation returns a conflict and the other process's file retains its contents

### Requirement: Preserve unsaved drafts during the editor session

The editor SHALL retain recoverable changes across idle cache eviction until the changes have been saved or the user resolves a conflict.

#### Scenario: An idle editor cannot save
- **WHEN** serialization fails, the file is locked or a conflicting revision prevents saving and the document becomes eligible for eviction
- **THEN** reopening it in the same session recovers the edits and permits retry or conflict resolution
