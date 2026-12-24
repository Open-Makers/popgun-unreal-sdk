# Security Policy

## Supply Chain & Release Integrity
- All prebuilt binaries published on `Open-Makers/popgun-unreal-sdk` are compiled in a private, isolated build pipeline using SHA-pinned GitHub Actions.
- Releases are gated behind a protected `sdk-release` deployment environment requiring human approval and release tags (`v*.*.*`).
- Every release ships with `SHA256SUMS.txt` and GitHub Artifact Attestations (SLSA Build Provenance).
- Complete client-side Rust, engine binding, and standalone test-game source code is published in this repository so every binary can be audited and reproduced locally.
- GitHub Actions execution is disabled on this public distribution repository.

## Reporting a Vulnerability
Please report security issues privately to the PopGun team via security@popgunservers.com.
