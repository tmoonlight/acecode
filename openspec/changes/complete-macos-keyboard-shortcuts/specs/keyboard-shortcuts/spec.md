## Purpose

为 ACECode 的桌面与浏览器用户提供与所在平台一致、可查询和可调整的快捷键，同时保护输入法、终端和编辑器的正常键盘操作。

## ADDED Requirements

### Requirement: Mac application defaults
The app SHALL use Mac-specific defaults for application actions and retain Windows/Linux defaults on those platforms. Displayed defaults SHALL trigger their corresponding actions in eligible contexts.

#### Scenario: Using a Mac keyboard
- **WHEN** the user runs the Mac desktop app with default shortcuts
- **THEN** Cmd+N starts a session, Cmd+[ and Cmd+] navigate back and forward, Cmd+. stops active work and Cmd+, opens settings
- **AND** Cmd+D controls enabled dictation, Ctrl+Cmd+F toggles presentation, Cmd+Option+[ locates the current file, and Ctrl+backquote toggles the terminal

#### Scenario: System and editor commands
- **WHEN** a Mac user switches windows with Cmd+backquote, uses Control editing keys or enters text through an IME
- **THEN** the app leaves the corresponding native operation alone
- **AND** full-screen presentation never opens conversation find

### Requirement: Discoverable Mac bindings
Settings SHALL show, search, record, validate, persist and restore the same Mac shortcuts used by dispatch and hints, including Command with Option, Shift or Control. Existing valid custom bindings SHALL take precedence over new defaults.

#### Scenario: Command key symbol
- **WHEN** a Mac shortcut includes the Cmd key name
- **THEN** the settings keycap, recorder and action hints display ⌘ alongside Cmd, and searching by either form still finds the action

#### Scenario: Edit and reset a combination
- **WHEN** a Mac user searches for Cmd, Command or ⌘, edits a binding and reloads
- **THEN** the new shortcut is searchable and active and the previous one no longer triggers that action
- **AND** restoring it reinstates the platform default unless another binding owns it

#### Scenario: Reserved and competing keys
- **WHEN** a user records an app conflict or a reserved system shortcut
- **THEN** the editor identifies the problem and leaves effective preferences intact

### Requirement: Contextual send and confirmation
The app SHALL show platform-appropriate shortcuts for alternative sending, forked sending and contextual confirmations, and handle each keypress at most once.

#### Scenario: Reply recommendation
- **WHEN** a visible next-step recommendation can be accepted on Mac and the user presses Cmd+Enter in the main composer
- **THEN** the first recommendation is accepted once and the draft remains intact

#### Scenario: Composer modes
- **WHEN** no recommendation is active and the Mac user presses Cmd+Enter or Cmd+Option+Enter with default settings
- **THEN** the composer uses the alternate send mode or the forked conversation respectively
- **AND** the shortcut settings list both combinations
