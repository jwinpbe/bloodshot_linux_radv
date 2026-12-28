# Security Policy

> [!WARNING]
> **Bloodshot is early pre-alpha (`0.x`) and runs on the Blood version pinned in [`scripts/BLOOD_SHA`](../scripts/BLOOD_SHA) and [`scripts/install-toolchain.sh`](../scripts/install-toolchain.sh). Do not render untrusted films or scenes without OS-level isolation.**

## Report a vulnerability

This is an unofficial fork. First check whether the problem also happens on the stock [`anomalyco/bloodshot`](https://github.com/anomalyco/bloodshot) commit named in the [README](../README.md).

### In upstream Bloodshot

If stock upstream is affected, report it privately to Anomaly through [upstream's GitHub Security Advisories](https://github.com/anomalyco/bloodshot/security/advisories/new). Please do not open a public issue. Include:

- The component and version (`bloodshot --version`) or commit.
- Your operating system and architecture.
- The smallest reproducer that shows the problem, and its impact.

Anomaly's policy is to acknowledge the report, work on a fix with you, and coordinate disclosure. Upstream fixes only its latest release and `dev`.

### Only in this fork

- Do not open a public issue, pull request, or discussion with exploit details.
- Do not send it to Anomaly's advisory page, since Anomaly does not maintain this fork.
- If private vulnerability reporting is enabled on this fork's GitHub Security tab, report it there. Otherwise, no private security contact is published for this fork yet.

## What is in scope

- **Native rendering and media bindings** (`src/mac/`, `src/linux/`, `src/win/`, `tools/frames/`): memory-safety bugs when decoding untrusted images, videos, EXR frames, glTF/OBJ geometry, or project/IPC inputs.
- **CLI, installer and self-update** (`src/cli/`, `.github/release/install.sh`, `scripts/install-toolchain.sh`): flaws in download verification, code-signature or ed25519 signature checks, receipt handling, or archive extraction.
- **Build and release tooling** (`.github/workflows/`, `.github/release/`, `thorn.js`): anything that exposes release credentials or alters a published artifact.

## Trust boundaries

- **Films are programs:** Compiling or running a `.blood` film executes code with your normal user permissions. It is not a sandbox.
- **Build cache:** Delete any `.blood/` or `target/` directory that came from an untrusted copy of the repository and let Blood rebuild it.
- **Windows and Linux headless support** are experimental throughout `0.x`.
