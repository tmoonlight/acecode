## Purpose

消息通道让用户在即时通讯应用中阅读助手回复。支持图片的插件依次展示文字和图表，让每张图紧跟引出它的文字，保留原文的阅读顺序。

## ADDED Requirements

### Requirement: Figures follow reply order
For plugins advertising `image`, ACECode SHALL send each top-level visual or mermaid figure in its original position between nonblank text segments, without inserting numbered markers. All segments retain the reply context.

#### Scenario: Multiple figures
- **WHEN** a reply contains text A, a visual figure, text B, a mermaid figure and text C
- **THEN** the plugin receives A, image 1, B, image 2 and C in order

#### Scenario: Adjacent images or no surrounding text
- **WHEN** two figures are separated or surrounded only by whitespace
- **THEN** the plugin receives only the two image cards in order

#### Scenario: Rendering fails
- **WHEN** a figure cannot be rendered or fitted to the size limit
- **THEN** its usual visual placeholder or mermaid source occupies the same position before later messages

#### Scenario: Plain plugin
- **WHEN** the plugin does not advertise `image`
- **THEN** visual placeholders and mermaid source remain in the original text

### Requirement: Drafts stop at the first figure
When sending figures as images, ACECode SHALL stream only the text before the first figure and resolve any visible draft once.

#### Scenario: Text before a figure
- **WHEN** a draft includes text before a figure and the reply continues after it
- **THEN** only the first text segment finalizes the draft with its stream ID and later text is sent separately after the image

#### Scenario: Figure first
- **WHEN** the final reply starts with a figure
- **THEN** any visible draft is discarded before the image and subsequent text does not replace the draft
