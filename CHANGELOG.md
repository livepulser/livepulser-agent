# Changelog

All notable changes to this project are documented in this file.
The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the project uses [Semantic Versioning](https://semver.org/).

## [Unreleased]

## [1.2.0] - 2026-12-17

### Added

- Choose the disk and network adapter to report. A new installation with a terminal first shows a full-screen chooser (keyboard and mouse) before the key prompt; `--disk` and `--network` (`-Disk`, `-Network` on Windows) choose without it, and `--choose` shows it on an upgrade, starting on the current choice. The choice is saved on the server, where the dashboard can change it. Esc cancels the installation with nothing changed.
- **Overall** disk: all local disks as one (total and used space summed, each filesystem counted once). USB and removable disks are left out unless the system runs from one. The alert still fires when any single disk passes the limit: reports carry the fullest disk's usage (`disk_max_percent`) and name (`disk_max_path`) in telemetry schema 3.
- **Overall** network: the traffic of every physical adapter summed (loopback, Docker, bridges, VPN and other virtual adapters are left out).
- The agent sends the list of its disks and adapters (`PUT /v1/resource/{id}/inventory`) when it starts, when the list changes (checked every 5 minutes) and once a day, so the dashboard can offer the same choice. A server without this endpoint is asked again a day later.
- `livepulser-agent --choose` shows the chooser on its own, and `--save-choice` saves a choice for the configured monitor.

### Compatibility

- Without Overall the agent still sends telemetry schema 2, so it works with servers that do not know schema 3.

## [1.1.4] - 2026-12-07

### Fixed

- The Linux installer no longer stops at the user step on SUSE Linux Enterprise 15 (and any system whose `login.defs` has `USERGROUPS_ENAB no`). There `useradd` does not create a group of the same name, so the install stopped with `chgrp: invalid group: 'livepulser-agent'`. The installer now creates the `livepulser-agent` group itself, and running it again repairs a user that an earlier failed run left without the group.
- The Windows one-line install (`irm .../install.ps1`) now works with the default execution policy of Windows client editions. It ran `install.ps1` from the downloaded archive as a file, which that policy blocks; scripts are now allowed for that PowerShell process only.

## [1.1.3] - 2026-12-07

### Fixed

- The Windows installer failed with `sc.exe create failed (1639)` in Windows PowerShell 5.1, the PowerShell that ships with Windows: the quoted program path in the service command reached `sc.exe` split at the first space. The installer now passes that command line unchanged, and the release checks the service it creates under Windows PowerShell 5.1 and PowerShell 7.

## [1.1.2] - 2026-11-28

### Changed

- Linux release builds now run on glibc 2.28 or later: Ubuntu 20.04, Debian 12, RHEL/Rocky/AlmaLinux 8 and 9, Amazon Linux 2023, Fedora and openSUSE Leap 15. Before, they needed glibc 2.35 (Ubuntu 22.04 or Debian 12). The binary still uses the system's libcurl, so the distribution's updates keep TLS current.
- Every release file has a build provenance attestation: check one with `gh attestation verify FILE --repo livepulser/livepulser-agent`.

## 1.1.1 - 2026-11-20

### Fixed

- Changing only the upload interval in the dashboard no longer stops interval uploads. Before, the agent kept sampling but only uploaded on threshold breaches and recoveries, so the monitor showed as offline in between. Restarting the agent also cleared it.

## 1.1.0 - 2026-11-13

### Added

- One-line installers published with every release. On Linux and macOS, `install.sh` downloads the archive for the machine, checks it against `SHA256SUMS`, creates the service account, writes the configuration and key, runs `--check` with the new binary, and only then installs and starts the service. On Windows, `install.ps1` downloads and verifies the zip and runs its installer. Both ask for the API key instead of taking it on the command line, and running them again upgrades the agent.
- `install.sh` installs libcurl with the system package manager when it is missing.

### Changed

- The Windows `install.ps1` keeps the current API key when Enter is pressed at the prompt (same monitor only), and points an existing configuration at the given `-MonitorId`. Before, an existing `agent.conf` kept its old monitor ID.
- Prereleases (tags such as `v1.2.0-rc.1`) are published as GitHub prereleases, so `releases/latest` always points at a stable release.

## 1.0.0 - 2026-11-10

First public release.

### Added

- Collectors for CPU, memory, swap, disk and network usage on Linux (procfs and `statvfs`), macOS (Mach host statistics, `sysctl` and `statfs`) and Windows (`GetSystemTimes`, `GlobalMemoryStatusEx`, paging-file performance counter, `GetDiskFreeSpaceExW` and `GetIfEntry2`).
- Network interface selection: the dashboard setting wins. Otherwise the primary IPv4 or IPv6 default route is used, and an ambiguous choice is reported as unavailable.
- Protocol version 2 client. The agent samples every `sample_seconds` (10 s by default) and uploads batches of up to 60 samples every upload interval (30–3600 s, 60 s by default). Samples that fail to upload are kept and sent with the next upload. Unavailable readings are sent as explicit `null` values.
- Configuration is cached with an ETag. Changes are picked up from the `LP-Config-Version` header on upload responses; otherwise the agent polls once an hour, or every minute while paused.
- Local threshold evaluation using the monitor's breach time, recovery time and recovery margin. A breach or recovery uploads immediately (at most four times a minute), so alerts open within the configured breach time. Changing a threshold or the recovery margin restarts the timers it affects; an open alert is kept.
- HTTPS transport using libcurl on Linux and macOS and WinHTTP on Windows. Redirects and system proxies are never followed implicitly.
- Session state with atomic, flushed sequence reservations in blocks of 256, guarded by an exclusive lock. A session the server has retired is replaced once per process after the conflict outlasts the offline lease.
- Response handling for each status code:
  - backoff with jitter for errors;
  - `Retry-After` honoured on 429;
  - configuration refetch on 409;
  - telemetry paused on 403;
  - sending stopped on 401 until the key is reloaded.
- `--check` mode for verifying an installation. It prints the sample interval and alert timing, and exits with distinct codes for authentication (77) and configuration (78) failures.
- `--log-file` with size-based rotation.
- Service integration: a hardened systemd unit, a launchd daemon with install and uninstall scripts, and a Windows service (`--service`) with PowerShell install and uninstall scripts.
- Release archives for Linux (amd64, arm64), macOS (universal) and Windows (amd64), with a `SHA256SUMS` file.
- Unit tests with procfs fixtures, and an integration test against a local fake API, run under AddressSanitizer and UndefinedBehaviorSanitizer where available. CI covers Linux (amd64, arm64), macOS (arm64, x86_64) and Windows.

[Unreleased]: https://github.com/livepulser/livepulser-agent/compare/v1.2.0...HEAD
[1.2.0]: https://github.com/livepulser/livepulser-agent/releases/tag/v1.2.0
[1.1.4]: https://github.com/livepulser/livepulser-agent/releases/tag/v1.1.4
[1.1.3]: https://github.com/livepulser/livepulser-agent/releases/tag/v1.1.3
[1.1.2]: https://github.com/livepulser/livepulser-agent/releases/tag/v1.1.2
