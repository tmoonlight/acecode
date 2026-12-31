# Spec Delta

## Purpose

Give a session a user-selected, independent second opinion at decision points while keeping execution and authorization with the original agent.

## ADDED Requirements

### Requirement: Session choice
The system SHALL default to off and support /advisor for status or selection, a saved or account catalog model name to enable, and off to disable. Choices SHALL stay with the session and leave the main model unchanged.

#### Scenario: Resume and revoke
- **WHEN** a user picks a model and resumes the session
- **THEN** its selection is retained until changed or turned off, and a different session remains off

#### Scenario: Account model removed
- **WHEN** a selected account catalog model is no longer available
- **THEN** the advisor is unavailable and no substitute receives the conversation

#### Scenario: Invalid choice
- **WHEN** a user selects a missing model or a runtime that cannot run without tools
- **THEN** the command reports an error and retains the existing choice

### Requirement: Bounded consultation
The agent SHALL offer a parameterless consultation only when enabled and allowed. It SHALL send quoted task evidence including tool outcomes to the selected model without tools. Advice MUST NOT grant permissions. Users SHALL be able to choose compact or full text and see the model, outcome and reported token usage.

#### Scenario: Review evidence
- **WHEN** the main model seeks guidance after a failed test
- **THEN** the advisor receives the failure, and its recommendation returns as tool output to the main model

#### Scenario: Failure or excessive calls
- **WHEN** a consultation times out, fails or exceeds the turn limit
- **THEN** the main model can proceed without advice and no fallback model receives the context

#### Scenario: Cancellation
- **WHEN** a user interrupts during consultation
- **THEN** waiting stops and late advice cannot mutate the session

### Requirement: Visible activation on a new task

A successful advisor selection SHALL show a single activation notice naming the saved model even when it is the first command of a new task. Changing scope SHALL keep the same concise title. Changes SHALL remain available in transcript history and outside provider input.

#### Scenario: Direct command before subscription
- **WHEN** a user runs /advisor with a saved name from the new-task page before live events are connected
- **THEN** the loaded conversation shows the activation once with no user turn and first-message worktree selection remains available

#### Scenario: Select in the picker
- **WHEN** a user selects a compact or full text advisor through the picker
- **THEN** the Chinese title reads “开启顾问” followed by the model name and remains visible after switching away and returning
