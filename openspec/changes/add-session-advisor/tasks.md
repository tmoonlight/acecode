# Tasks

## 1. Session controls

- [x] 1.1 Persist session choice and implement TUI and daemon commands. Cover parsing and restored metadata with tests and document the command API.

## 2. Consultation

- [x] 2.1 Add the tool-free advisor with scope, call budget, cancellation and token reporting. Cover these with fake-provider tests.
- [x] 2.2 Integrate the turn policy, guidance and tool lifecycle. Verify enabled and disabled turns against a fake model.

## 3. User interface and integration

- [x] 3.1 Add a desktop/web picker, scope disclosure and command routing. Cover routes in JS tests and check the picker in the app.
- [x] 3.2 Run focused native tests, web tests and build, OpenSpec validation and diff checks.

## 4. Activation feedback

- [x] 4.1 Persist changes as transcript-only notices, verified by a fresh-session command regression test.
- [x] 4.2 Show the concise activation title for both scopes and verify direct and picker activation from the new-task page, including history reload.
- [x] 4.3 Keep first-message worktree selection available after advisor-only notices and cover the boundary in JS tests.

## 5. Account model selection

- [x] 5.1 Resolve account catalog profiles when selecting and using an advisor, including the daemon configuration snapshot.
- [x] 5.2 Cover selection, restored choices, catalog removal and daemon command handling with isolated tests.
