# claw_bundle

Streaming codec for the Skills Lab `.espbundle` v1 format shared by App and Skill packages.

- `claw_bundle_extractor_*` accepts bundle bytes in arbitrary chunks and writes files into a caller-owned directory. The whole file table is checked against the configured limits, path rules and optional device path filter before the first file is created. Each file CRC is verified when it completes, and the whole-bundle SHA-256 in `claw_bundle_extractor_finish()`. `claw_bundle_extractor_received()` is the resume offset for an HTTP Range request.
- `claw_bundle_packer_*` scans a package directory, computes the file table up front and then streams the bundle, so an upload can send an exact `Content-Length`. Output is byte-identical to the Skills Lab reference packer.

Paths must be printable ASCII without `\` or `:`, with non-empty segments that do not end in `.` or a space. Case aliases and file/directory conflicts are rejected because FAT names are case-insensitive. UTF-8 paths, which the format allows, are reported as `ESP_ERR_NOT_SUPPORTED`.

| Error | Meaning |
| --- | --- |
| `ESP_ERR_INVALID_RESPONSE` | Malformed bundle, unsafe path or trailing data |
| `ESP_ERR_NOT_SUPPORTED` | Unknown version or flags, or a path the device cannot store |
| `ESP_ERR_INVALID_SIZE` | A limit or the expected size was exceeded, or the bundle is truncated |
| `ESP_ERR_INVALID_CRC` | File CRC or bundle SHA-256 mismatch |
| `ESP_FAIL` | Filesystem or hash failure |

An extractor failure is sticky. Files already written stay in the target directory, which the caller removes.
