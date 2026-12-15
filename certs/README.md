# Embedded CA bundle

`ca-bundle.pem` is a PEM bundle of public root CA certificates
snapshotted from the machine root store by
`scripts/generate_ca_bundle.ps1` (Windows). At build time CMake
converts it into a string literal compiled into the
`zeta_providers` library (`embedded_ca_pem()`), and the curl
transport passes it as an in-memory CA blob when no caller
supplied bundle is configured. Regenerate it on the target
machine with the script above before release builds; CI should
pin the generated file as committed.

The bundle contains public certificates only - no keys, no
credentials.
