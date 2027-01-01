# Security policy

## Reporting a vulnerability

Please use the repository's [private vulnerability reporting form](https://github.com/ttldtor/reader/security/advisories/new) when GitHub makes it available.
If that form is unavailable, open an issue asking for a confidential contact
without including a document, exploit, secret, personal data or technical details.
Do not place security reports or sensitive documents in public issues.

Include the affected release and platform, the expected behavior, the observed
impact and a minimal original reproduction if one can be shared privately.
The reporting workflow does not imply a guaranteed response time.

## Supported versions and trust boundaries

Start with the latest release listed on the repository's Releases page.
Reports affecting earlier releases are also useful, especially when they still
affect the current release. A release must have its own qualification evidence.

Document text, metadata and terminal replies are untrusted inputs. Opening and
displaying a document must not implicitly grant permission to execute commands,
write arbitrary files, use the clipboard or contact a remote service. Security
checks provide evidence for specific paths and configurations. They cannot prove
the absence of every vulnerability.

## Release verification

Published archive checksums detect accidental modification. Successful release
workflows also request GitHub artifact attestations for the exact archive bytes.
A workflow change does not add attestations to historical releases.
Check the workflow identity and source revision when verifying an attestation.

    gh attestation verify .\archive.zip --repo ttldtor/reader

The [security tools](tools/security/README.md) describe workflow checks and
read-only inspection of repository protection settings.
