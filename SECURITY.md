# Security policy

## Report a vulnerability privately

Use [GitHub Security Advisories](https://github.com/raihankhan-rk/bloodwright/security/advisories/new) to report a Bloodwright vulnerability to the maintainers. Do not file a public issue or pull request. Include the affected revision or version, platform, impact, and safe reproduction steps. Do not include real credentials or personal data.

For an issue in Blood, Blood Browser, or Playwright itself, follow that upstream project's reporting policy.

## Current security posture

Bloodwright is pre-alpha and has no supported production release. Blood Browser currently uses Blood's unaudited TLS implementation, and its worker processes provide crash containment, **not** a security sandbox. Treat browser debugging endpoints as privileged and keep them local or otherwise isolated. Use trusted content and synthetic data only; do not give the browser credentials or run it against untrusted websites or in production.

Replacing the TLS implementation with an audited dependency and adding OS-level worker sandboxing are [roadmap items](docs/ARCHITECTURE.md#roadmap), not available protections.
