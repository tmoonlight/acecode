# Web plugin management

## Purpose

Users can discover, install and manage plugins from either the main panel or Settings while retaining access to the configuration scope of their workspace.

## ADDED Requirements

### Requirement: Shared plugin management

The main panel and Settings SHALL expose the same add menu, official catalog and plugin details. Upload, import and catalog installation SHALL complete within the opening surface.

#### Scenario: Add from Settings

- **WHEN** a user opens Plugins in Settings with an empty or populated list
- **THEN** they can upload a directory or zip, import from Claude Code, or choose an official plugin, with the same preview and confirmation steps as the main panel.

#### Scenario: Create through chat

- **WHEN** the user chooses conversational creation from either add menu
- **THEN** the new task composer opens with the plugin creation draft ready to edit.

#### Scenario: Install with a workspace selected

- **WHEN** installation succeeds with a workspace selected in Settings
- **THEN** Settings keeps that scope and displays the effective workspace state, and a previously open main panel reflects the installation in its global list.
