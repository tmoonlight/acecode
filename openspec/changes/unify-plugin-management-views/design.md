# Design

## Context

The two entries already share row, detail, dialog and data primitives. The separate settings body lacks the main panel's catalog, add menu and installation handlers.

## Goals / Non-Goals

Share the management UI and keep the existing plugin APIs, workspace overrides and legacy connectors.

## Decisions

- Render one manager inside either the scrolling main panel or the Settings content area. Settings supplies its scope selector, legacy connectors and overlay layers.
- Use the existing install dialogs and chat creation callback. Only the chat action leaves Settings.
- Reconcile successful mutations in mounted views. Read the installed list for the selected scope because installation returns a global report.

## Risks / Trade-offs

Settings can cover a mounted main panel. Exercise this arrangement in a browser to check that portalled menus accept input and both views reflect successful installs.
