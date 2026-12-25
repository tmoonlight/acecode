## Purpose

People can identify an official plugin by its shipped icon while browsing the catalog, before downloading or installing the package.

## ADDED Requirements

### Requirement: Catalog images

The workshop SHALL expose supported raster icons up to 1 MiB from new and existing plugin packages with the same access restrictions as the package.

#### Scenario: Publication status changes

- **WHEN** a package with an icon is approved and later withdrawn
- **THEN** public access to the image follows public access to the package

#### Scenario: Unsupported file

- **WHEN** a package has no icon or contains only an oversized or unsupported image
- **THEN** its listing remains available without an icon

### Requirement: Plugin discovery

ACECode SHALL display available catalog icons in the main panel and Settings without downloading plugin archives. Only advertised images of current catalog entries may be retrieved through the daemon.

#### Scenario: Before installation

- **WHEN** a user views an official plugin with an available icon
- **THEN** its card and detail view show the image and a changed package can supply a new image

#### Scenario: Older workshop

- **WHEN** the workshop supplies no image and the corresponding official plugin has a local icon
- **THEN** its card can display the local icon without a workshop image request

#### Scenario: Image unavailable

- **WHEN** a usable image cannot be loaded
- **THEN** the default icon appears and plugin actions remain available
