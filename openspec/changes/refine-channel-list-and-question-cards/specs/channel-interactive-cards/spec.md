# Spec Delta

## Purpose

Channel plugins need bounded list pages and per-question rendering capabilities that preserve older integrations.

## ADDED Requirements

### Requirement: Bounded list pages

The channel SHALL show at most 100 rows per default list page with continuous numbering across pages in cards and text.

#### Scenario: A list crosses the page boundary
- **WHEN** a list contains 101 rows
- **THEN** the first page contains rows 1 through 100 and the second contains row 101 with its original action number

### Requirement: Question card negotiation

The host SHALL advertise `split_question_cards` and deliver each AskUserQuestion prompt and its updates using the matching explicitly supported type, falling back to the generic question type or text.

#### Scenario: A plugin requests both types
- **WHEN** a single-select question is followed by a multi-select question
- **THEN** the plugin receives `question_single` and `question_multi` respectively and each update uses the corresponding card ID and type

#### Scenario: A plugin has only legacy support
- **WHEN** the plugin declares only `question` or boolean `cards: true`
- **THEN** both modes use `question` with the original `multi_select` flag and answer format

#### Scenario: A plugin supports one type without generic fallback
- **WHEN** a plugin declaring only `question_single` receives a multi-select prompt
- **THEN** it receives the prompt once as text and no unsupported card update
