# Security policy

## Supported versions

rea-jackcess is no longer actively maintained. No version receives scheduled security
updates. Reports may still be submitted privately. Responses and fixes are not guaranteed.

## Reporting a vulnerability

Do **not** open a public issue for a suspected vulnerability.

If GitHub displays **Report a vulnerability**, use that private reporting form.
Include:

- the affected version or commit;
- a minimal reproducer or the exact bytes needed to reproduce;
- the platform, compiler and build options;
- whether the result is a crash, hang, excessive memory use, or incorrect data exposure.

If private reporting is unavailable, contact the repository maintainers through GitHub and ask for
a private channel before sending details.

## Scope

rea-jackcess parses untrusted database files. Reports are in scope when they involve:

- memory-safety defects (out-of-bounds read/write, use-after-free, integer overflow);
- denial of service through malformed files (unbounded allocation, pathological loops or very long
  processing time);
- unintended file modification by a read-only open;
- disclosure of data outside the requested database or linked source.

## Hardening

The read path is covered by Linux x86_64/ARM64 tests, ASan/UBSan builds, and a libFuzzer target
(`fuzz/`). Submit new fuzz findings or regression inputs through the private channel above.
