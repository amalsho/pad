# pad

Lightweight terminal text editor written in C with `ncurses`.

## Features

- Line numbers
- Syntax highlighting
- Undo / Redo
- Mouse click, wheel scrolling, and drag-to-select
- Shift + Arrow selection (with ANSI escape fallback)
- Copy / Cut / Paste (`Ctrl+K`, `Ctrl+X`, `Ctrl+V`)
- Toggle selection (`Ctrl+B`), save (`Ctrl+O`), quit (`Ctrl+Q`)

## Install (Debian / Ubuntu)

Download `pad_1.1.0_amd64.deb` from [Releases](https://github.com/amalsho/pad/releases), then run:

```bash
sudo apt install ./pad_1.1.0_amd64.deb
