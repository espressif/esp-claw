# Security Policy

## Reporting a Vulnerability

Responsible vulnerability reports for ESP-Claw are highly valued. If you discover a security issue in the firmware, Rust Agent runtime, Web Console, or MCP endpoints:

1. **Do not** disclose exploit details in public GitHub issues before maintainers have had a chance to investigate.
2. Report the issue privately with clear reproduction steps, affected component/board, and impact assessment through Espressif's vulnerability reporting channels or repository security advisories.

## Bug Bounty Notice

ESP-Claw is **not currently included in the Espressif Bug Bounty Program**. While responsible vulnerability reports are greatly appreciated and reviewed promptly, no monetary reward is promised or guaranteed under this policy.

## Deployment Security Boundaries

Note that `edge_agent`'s LAN **Web Console** and optional **MCP Development** endpoints assume a trusted local network and do not provide built-in authentication. Never expose them directly to the public Internet; see the [Security & Permissions](https://esp-claw.com/en/develop/architecture/security-model/) documentation for details.
