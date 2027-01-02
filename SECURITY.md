# Security Policy

## Reporting a Vulnerability

If you discover a security vulnerability in Shellstead, please do **not** open a public issue.

Use one of the following private channels:

- **GitHub Security Advisories:** <https://github.com/Vladush/shellstead/security/advisories/new>
- **Email:** `contact.github.submerge594@slmails.com`

Include reproduction steps, affected version/commit, platform details, and any proof-of-concept input.

## Security Model Overview

- **IPC & Authentication:** `shellstead-muxd` binds private `AF_UNIX` sockets inside owner-only directories (`0700` / protected Win32 ACL, socket `0600`). Optional IPv4 loopback TCP mode binds `127.0.0.1` only (`SO_EXCLUSIVEADDRUSE` on Windows) and requires a 256-bit random hex token checked in constant time.
- **Process Isolation:** Process creation avoids shell interpolation (`execve` / `CreateProcessW`) except when explicitly requested (`sh -c` / `cmd.exe /C`). Agent hooks fail open with bounded timeouts and never invoke a shell.
- **Untrusted Input Bounds:** IPC/MCP frames enforce a 1 MiB request cap and maximum JSON nesting depth (`64`); layouts enforce NUL-free validated schemas up to 16 MiB.
