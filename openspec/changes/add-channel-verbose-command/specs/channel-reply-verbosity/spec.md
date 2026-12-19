# Spec Delta

## Purpose

Channel replies need a choice between a quiet chat that shows only answers and one that follows every step of a turn.

## ADDED Requirements

### Requirement: Final reply by default

With `channels.verbose` unset or false, a channel SHALL send only the last reply of each turn and SHALL send it as soon as its step finishes.

#### Scenario: A turn with tool steps
- **WHEN** a turn writes text and calls tools in two steps and then answers
- **THEN** the chat receives the answer only

#### Scenario: A turn stops for the user
- **WHEN** a step writes text and then requests an approval or asks a question
- **THEN** that step's text is sent before the request and text from earlier steps is not

#### Scenario: A turn ends with a recap
- **WHEN** a step writes the answer and calls `task_complete`
- **THEN** the answer is sent before the recap, and a recap in a step of its own is sent without text from earlier steps

#### Scenario: A turn ends without an answer
- **WHEN** a turn is stopped or fails after its last step called a tool
- **THEN** the last text it wrote is sent once when the turn ends

#### Scenario: A message joins the turn after an answer
- **WHEN** a complete reply is followed by a steered message and a second reply in the same turn
- **THEN** both replies are sent

#### Scenario: Files from an interim step
- **WHEN** a tool produces a file before the answer
- **THEN** the file is sent immediately without that step's text

### Requirement: Every step on request

With `channels.verbose` true, a channel SHALL send the text of every step in order.

#### Scenario: Turning it on during a turn
- **WHEN** the owner sends `/verbose on` while a turn is running
- **THEN** the step text currently held and every later step are sent

### Requirement: One shared persistent setting

`/verbose`, the Messaging channels page and config.json SHALL read and write the same value, which applies to all channels and survives restarts.

#### Scenario: Changed from a chat
- **WHEN** the owner sends `/verbose on` or `/v on`
- **THEN** config.json stores `channels.verbose` as true and an open settings page shows the switch on

#### Scenario: Changed from the settings page
- **WHEN** the switch is turned off
- **THEN** `/verbose` without an argument reports that only the last reply is sent

#### Scenario: Not the owner
- **WHEN** another approved contact sends `/verbose off`
- **THEN** the command is refused and the setting is unchanged

#### Scenario: Saving fails
- **WHEN** config.json cannot be written
- **THEN** the chat or the page reports the failure and the old value stays in effect

### Requirement: Drafts follow the setting

While only the last reply is sent, a streaming platform SHALL receive a draft only after a step has written 200 characters, and a draft that turns out to be an interim step SHALL be withdrawn.

#### Scenario: A short interim step
- **WHEN** a step writes a short note and calls a tool
- **THEN** no draft is sent for it

#### Scenario: A long interim step
- **WHEN** a draft was already sent and the step then calls a tool
- **THEN** the draft is discarded with reason `replaced` when the next step starts
