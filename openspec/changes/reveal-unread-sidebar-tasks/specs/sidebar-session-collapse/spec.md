## ADDED Requirements

### Requirement: Unread tasks remain discoverable in the Tasks section
The sidebar SHALL show a green, keyboard-accessible locator in the Tasks heading whenever this section contains unread sessions, including rows beyond the current page and members of collapsed groups.

#### Scenario: The only unread task is off screen
- **WHEN** the Tasks section is collapsed or its only unread session is on a later page
- **THEN** the locator is visible without hovering
- **AND** activating it expands the section and enough rows to bring the unread title into view and focus it without opening or marking the session read

#### Scenario: Multiple unread sessions
- **WHEN** the user activates the locator repeatedly while tasks remain unread
- **THEN** the locator cycles through unread sessions in displayed order, expanding a group as needed to reach a real session
- **AND** the selected conversation and task sort order remain unchanged

#### Scenario: Last unread session leaves the section
- **WHEN** the last unread session is read, archived or pinned and only read or running sessions remain
- **THEN** the Tasks locator disappears
