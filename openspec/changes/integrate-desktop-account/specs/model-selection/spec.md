## MODIFIED Requirements
### Requirement: Model selection uses saved models only
The system SHALL offer saved models plus temporary managed profiles on authenticated Desktop only. It MUST NOT expose or accept a synthetic (legacy) entry.
#### Scenario: Listing models
- **WHEN** a signed-out user lists models
- **THEN** only saved models are returned
#### Scenario: Selecting a model
- **WHEN** a user selects a profile
- **THEN** it resolves against saved profiles or the authenticated account catalog or fails without changing the provider
#### Scenario: Managed and custom
- **WHEN** signed in
- **THEN** chat models with input multipliers precede a custom group with all saved models. Image-only models are excluded.
#### Scenario: Publication changes
- **WHEN** the signed-in desktop refreshes its model list
- **THEN** managed choices are restricted to the published subset of API discovery, even if an older conversation references a hidden model. Custom models and refresh remain available when the published set is empty.
