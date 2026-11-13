# Native IM platform support

This component owns common attachment handling for the network IM backends. It
does not depend on Lua or the capability registry. Platform connections are
migrated into this component in subsequent batches; Local/Web is a separate
`claw_im_local` component so local UI does not pull in network protocols.

`claw_im_attachment_guess_extension` copies a dot plus at most seven alphanumeric
characters into `CLAW_IM_ATTACHMENT_EXT_BYTES` bytes. Filename and URL queries or
fragments never become part of a filesystem name. Unknown extensions fall back to
the MIME mapping or `.bin`. `normalize_url` converts protocol-relative URLs to
HTTPS and validates HTTP(S) authority syntax; insufficient space fails instead of
truncating the URL.

`build_saved_paths` accepts a host-configured DATA root, platform/kind names and
remote chat/message IDs. Full 64-bit hashes form the chat directory and message
basename, so path separators, dot components, long IDs and sanitization collisions
cannot change the destination directory. Hashes are filename identifiers, not an
authentication primitive. New files use this layout; existing attachment files
and saved references are not moved. Original filenames remain in metadata only.
Paths follow the firmware's FAT filesystem rules and must remain under DATA.

`download_url_to_file` defaults to 2 MiB, accepts an explicit limit up to 16 MiB,
limits headers to 8 KiB, and rejects redirects. It uses a 30-second overall bound,
at most 2 seconds per socket wait, and a borrowed caller cancellation/deadline
context. Callback errors remain sticky even if the HTTP SDK ignores them. Only a
nonempty, complete 2xx response can commit. It does not retry network requests or
log signed URLs, tokens, or response bodies. DNS/SDK blocking sections still obey
their own platform timeout behavior.

`save_buffer_to_file` accepts at most 16 MiB and checks cancellation between 4 KiB
writes. Both APIs exclusively create a temporary file in the destination's parent,
flush/fsync/close it, check cancellation, and rename it into place. Failed writes,
downloads, cancellation or rename preserve the previous destination; temporary
files owned by the call are removed. A filesystem that refuses replacement rename
returns an error rather than deleting an existing file first. This is not a claim
of power-loss atomicity on every SD card. Callers serialize writes when ordering
to the same destination matters.

`build_payload_json` returns one malloc-owned complete metadata object through its
output parameter, or an explicit invalid-argument, size-limit or allocation error.
Every JSON allocation is checked; escaped metadata must fit within 64 KiB.
`saved_at_ms` is an exact decimal string; bounded `size_bytes` is a number. A source
key cannot overwrite a standard field. The caller releases the returned string.

`test_host/run_tests.py` uses real file operations, Gateway controls, cJSON and
attachment code under ASan/UBSan; only HTTP, time/random and the DATA mount are
host doubles. The URL policy shared with Lua HTTP/MCP lives in `claw_utils`.
