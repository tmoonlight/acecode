## 1. Presentation file writes

- [x] 1.1 Add regression tests for sibling preservation and creation conflicts, and implement exclusive staging and atomic installation.

## 2. Unsaved editor drafts

- [x] 2.1 Cover failed serialization, save rejection and conflict eviction, retain the draft and verify successful retry.

## 3. Verification

- [x] 3.1 Run native presentation tests, Web tests and the Web build. Record the release decision and verification.

The release review reproduced both native data-loss cases before the fix. Windows passed 79 presentation tests with the sample folder enabled. The browser editor passed 51 checks against a local daemon. On Linux the writer passed creation, replacement, collision and failure cleanup checks. The integrated Web tests and production build passed. The stable release is on hold.

The integrated Windows suite finished with 7,632 passed, 22 skipped and zero failures. One additional test was disabled. The Windows background cancellation case that originally failed also passed 30 consecutive runs after the process-tree fix.
