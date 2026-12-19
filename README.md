# 5250ng

5250ng is a TN5250 terminal emulator for IBM i (AS/400) on Linux, macOS, and Windows.

[![Latest release](https://img.shields.io/github/v/release/5250ng/5250ng)](https://github.com/5250ng/5250ng/releases/latest)
[![Build status](https://img.shields.io/github/actions/workflow/status/5250ng/5250ng/build.yml?branch=main)](https://github.com/5250ng/5250ng/actions/workflows/build.yml)

![5250ng displaying the i5/OS main menu in a terminal tab](.github/i5_OS_Login.png)

## Get started

1. [Download 5250ng](https://github.com/5250ng/5250ng/releases/latest) for your platform. See the [installation guide](docs/installation.md) for dependencies and source builds.
2. Open **Session → Connect…** and enter your IBM i hostname. Enable TLS if your host supports it. The default port is 23, or 992 with TLS.
3. Save the connection with **Session → Save Session** to reuse it later.

## Features

- **Tabbed TN5250 sessions** with TLS, saved profiles, auto-connect, 24×80 and 27×132 displays, and configurable EBCDIC code pages.
- **Customizable terminal** with built-in and custom themes, CRT effects, background images, keyboard remapping, and clickable function keys, menu options, and URLs.
- **Screen history and capture** with PNG screenshots, session logs, PCAP recording and replay, and MP4 or WebM recording and export.
- **Printer sessions** that preview IBM i print jobs, save them as text or PDF, or send them to a system printer.
- **Macros and scripting** that turn recorded keystrokes into editable 5250script programs. Scripts can read the screen, prompt for input, and branch on what the host displays.
- **MCP and AI automation** with an authenticated local MCP server for desktop or headless operation and a built-in assistant that supports OpenAI, Anthropic, and local models.

## Documentation

- [Installation and source builds](docs/installation.md)
- [Terminal guide](docs/terminal.md) for profiles, themes, recording, and diagnostics
- [5250script language reference](docs/5250script.md)
- [MCP server and headless operation](docs/mcp.md)
- [Built-in AI assistant](docs/ai-assistant.md)

## Contributing

[Issues](https://github.com/5250ng/5250ng/issues) and pull requests are welcome. 5250ng was created by [@p0dalirius](https://github.com/p0dalirius) and is distributed under the [GNU General Public License](LICENSE).
