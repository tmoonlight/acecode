## Purpose

Help people distinguish documents delivered in the current chat turn from links used to discuss existing files.

## ADDED Requirements

### Requirement: Cards belong to the turn that produced each document

Web and desktop chat SHALL require evidence of a write to the same file in the current turn before showing an output card. References in the final reply or completion summary SHALL remain clickable without creating cards on their own. Live and restored turns SHALL follow the same rule.

#### Scenario: Clarification after two deliveries

- **WHEN** one turn creates a presentation, a second produces a Word document, and a third links to both without writing either
- **THEN** each of the first two turns retains its own card and the third has only inline links, including after reload

#### Scenario: Mixed references and outputs

- **WHEN** a turn reads one document, edits another, links to both, and produces a third file without linking it
- **THEN** only the linked edit and the new output receive cards, in that order, with each file appearing once

#### Scenario: Failed write

- **WHEN** a reply links to a file whose write failed and no output was detected
- **THEN** the link does not produce a card

#### Scenario: Repeated delivery

- **WHEN** a later turn writes a new version of a previously delivered document and links to it
- **THEN** both turns display their own card without duplicating the document in their change lists
