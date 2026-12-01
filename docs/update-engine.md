# Sange update engine

The current GitHub discovery route is keyed on repository ID 1401217473.
Sange resolves the download namespace using the canonical release object,
selects a single Stable asset using the current platform filename contract,
streams it into a temporary file
and verifies size and SHA-256 before committing the download. A second
integrity check runs on a worker before the existing system installer is
opened. A pending-install record is checked against the running application
version at the next launch. The Android adapter additionally compares the
archive package ID, current signing certificates and version code with the
installed application before requesting installation.

## Signed metadata design

Use the [TUF specification](https://theupdateframework.github.io/specification/latest/)
and an audited implementation. Provision an offline root and pin the initial
public root metadata in the first client supporting signed updates. Store
versioned root metadata, the highest fully verified metadata versions and the
highest applicable build for each channel atomically. Validate sequential root
rotation with both the previous and new root thresholds. Verify timestamp,
snapshot and targets before offering any installation. A network source,
including a mirror, only supplies bytes. Its identity does not grant authority
to sign releases.

Use TUF target metadata for file length and SHA-256. Version the Sange-specific
target metadata separately and include the application version, build number,
channel, package format, platform, architecture, minimum OS, package ID and
release notes. Select a format matching the installed distribution and
architecture before comparing versions. Use numeric Android version codes in
addition to SemVer. Channel changes must preserve downgrade protection.
Expose a channel only when the verified metadata includes releases for it.

Publish the target files before exposing new timestamp metadata. The release
workflow should read exact immutable package bytes, validate platform
identities, check the Android certificate against the current release and
verify that all uploaded bytes match the generated metadata. A draft can stage
the artifacts, and an independent workflow can check a published release
without any signing material. Root private keys belong outside CI. Delegate
only the release roles that need automation and define who can rotate or
revoke each key before enabling signed updates.

For a resumable downloader, bind a partial file to the verified target length
and digest, source and strong ETag. Resume with Range and If-Range and require
a matching 206 and Content-Range. A changed validator or a full 200 response
requires a clean restart. Verify the complete file before offering installation;
an ETag is only an HTTP cache validator. Store state without credentials or CDN
query strings.

## Migration

Sange through 2.2.0 has compiled-in GitHub namespace restrictions and needs a
one-time in-place upgrade after the owner move. Version 2.3.0 can discover a
compatible bridge release while the current GitHub namespace is available.
Keep the existing platform package and storage identities for the bridge.
Clients that ship with a pinned root must enforce signed metadata from their
first check. Root enrollment and signed publication are still pending.
