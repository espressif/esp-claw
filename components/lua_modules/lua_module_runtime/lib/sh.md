# sh

`require("sh")` runs a small POSIX shell subset and returns its text output. It is pure Lua over
`io`, `os`, `storage` and `runtime.regex`; `sleep`, system and network commands also need `time`,
`system`, `net` and, for `curl` and `wget`, `http`.
Prefer it for ad-hoc file operations such as `mkdir -p`, `ls`, `cp` and `rm -r`. For structured
data call native APIs such as `storage.listdir`, `system.tasks` and `net.ping`.

```lua
return require("sh").run("grep -n -i error logs/app.log | tail -n 20") -- relative to the DATA root
```

## API

- `run(command, options?)` merges stderr into stdout and returns the text when the exit status is
  0, otherwise `nil, {code = "command_failed", message, status, output}`; return both and report
  `message` instead of retrying variations. Option: `cwd`, the absolute starting directory
  (default: the DATA root); other keys raise an error.
- `execute(command, options?)` returns `stdout, stderr, status` like a POSIX shell; cut stdout turns
  status 0 into 1. `os.execute` and `io.popen` use it.
- `<name>(arg, ...)`, for example `sh.grep("-n", "TODO", path)`, runs one command with literal
  string arguments, without quoting or globbing, and returns like `run`. Any other name, such as
  `sh.exists`, raises an error: `sh` holds commands only, and file APIs live in `storage`.
- `edit(path, old, new, options?)` replaces the exact text `old` in a file of at most 256 KiB and
  returns `{replacements, bytes}`. It fails when `old` is missing, or occurs more than once unless
  `options.all` is true.

## Command line

- Single quotes, double quotes (with `\"` and `\\` escapes) and backslashes quote text. Unquoted
  `*` and `?` in the last path component expand to sorted entries (trailing `/` matches directories
  only); unmatched globs stay literal.
- `|` pipes output (at most 256 KiB between commands); `;`, newlines, `&&` and `||` chain commands
  by exit status. `<`, `>`, `>>`, `2>`, `2>>`, `2>&1` and `>&2` apply left to right before the
  command runs; `/dev/null` discards. `#` starts a comment.
- `&`, here-documents, shell loops/conditionals (`for`, `while`, `until`, `if`, `case`), unquoted
  `$`, backticks and parentheses are rejected; quote patterns such as `'end$'`. `cd` changes the
  directory for later commands of the same call.
- Exit status: 0 success, 1 failure (`grep` without a match too), 2 syntax error or unsupported
  feature, 127 unknown command.
- Output is kept to 7/8 of `runtime.context().max_inline_result_bytes`, leaving room for JSON
  escaping. The rest is dropped while commands run to completion, followed by
  `[output truncated at N of TOTAL bytes; append '| tail -c +N+1' to read the rest ...]`.
- `COMMAND --help` prints usage; `help` lists commands. Like a syntax error, an unknown command, an
  unsupported option, an option with a missing or invalid value, or an unsupported `find` test,
  `sed` command or `test` expression stops the whole command line, pipes included, and its message
  reaches the caller's stderr even through `2>` or `2>/dev/null`: `run` returns it as `message`,
  and `io.popen` and `os.execute` write it to the job output.

## Commands

- Files: `pwd`, `cd`, `ls [-alhR]`, `cat [-n]`, `head [-n N | -N] [-c BYTES]`,
  `tail [-n N | -n +K | -N] [-c +K]`, `wc [-lwc]`, `mkdir [-p]`, `rm [-rf]`, `touch`,
  `cp SOURCE... DEST` (files only), `mv SOURCE... DEST` (keeps an existing destination), `df [-h]`.
- Text: `echo [-n]`, `grep [-ivnclqowhHFEPr] [-m N] [-A N] [-B N] [-C N] [-e PATTERN]... [PATTERN]`,
  `sed [-n] [-i] [-E] [-e SCRIPT]... [SCRIPT]`, `sort [-rnu] [-k N[,M]] [-t SEP]`,
  `find [PATH...] [-name GLOB] [-iname GLOB] [-type f|d] [-maxdepth N] [-print]`, `uniq [-cd]`,
  `cut -f LIST [-d SEP] | -c LIST`, `hexdump [-C] [-n LEN]`.
- Control: `true`, `false`, `sleep SECONDS`, `test`/`[ ]` with `-e -f -d -s -n -z`, `=`, `!=`, `!`.
- System: `date [+FORMAT]` (`os.date` format plus `%s`), `uptime`, `free [-h]`,
  `tasks [-s cpu|stack|name|prio] [-n N] [-i MS]` (also `ps` and `top`), `uname [-asrvm]`,
  `reboot [-d SECONDS]`.
- Network: `ping [-c COUNT] [-i SECONDS] [-W SECONDS] [-s SIZE] HOST`, `dns NAME...`, `ifinfo [KEY]`,
  `nc -z [-v] [-w SECONDS] HOST PORT...`,
  `curl [-sSfLiIO] [-o FILE] [-X METHOD] [-H 'NAME: VALUE']... [-d DATA|@FILE] [-m SECONDS] URL`,
  `wget [-q] [-O FILE] [-T SECONDS] URL`.

Text commands take files, or read the pipeline input when given none or `-`. `find`, `ls -R` and `grep -r`
print directories/paths, descend at most 16 levels and fail beyond 4096 entries. `sort -k N` keys on
fields N to the end of the line.

### Patterns

`grep` and `sed` use POSIX regular expressions through `runtime.regex`: basic syntax by default and
extended syntax with `-E` (`grep -P` and `sed -r` mean the same). Basic syntax also accepts the GNU
`\|`, `\+` and `\?`. Both accept `\d`, `\w`, `\s` and their negations, `\b`, `\<` and `\>`;
`\d`, `\w` and `\s` also work inside `[ ]`. Back-references, lookaround, `(?...)` groups and lazy quantifiers such as `.*?` fail
with a hint before any line is read. `grep -F` matches literal text; several `-e` patterns match any of them.

- `grep`: `-w` matches whole words, `-o` prints each matched part, `-q` only sets the status,
  `-A`/`-B`/`-C N` print context lines (`-` after the line number, `--` between groups),
  `-h`/`-H` drop or force the file name prefix, `-i` ignores case.
- `sed` scripts hold commands separated by `;` or newlines: `s/PATTERN/REPLACEMENT/[gp]`, `p`,
  `d` and `q`, each with an optional address `N`, `$` or `/PATTERN/`, or a range `A,B`.
  Any character can delimit `s`. In the replacement `&` is the match and `\1`-`\9` the captures.
  `-n` prints only what `p` prints; `-i` rewrites each file (at most 256 KiB) in place.

### System and network

`tasks` shows pinned core, minimum free stack and, with run time statistics, CPU share over `-i MS`
(default 500). `uname -a` prints the application name, firmware version, ESP-IDF version and chip.
`reboot` schedules a restart through `system.restart`, which fails when the firmware does not support restarts. When the Agent runs this command through `lua_exec`, the user must confirm each restart.

`ping` allows count 1–20. `nc -z` opens and closes one TCP connection per port, prints each result
and fails if any port is closed. `curl` and `wget` go through the `http` module, so its host
allowlist and limits apply; redirects are always followed. `curl` prints the body (at most 256 KiB,
text only) unless `-o FILE` or `-O` saves it; `-d` sends a POST body, `-f` fails on HTTP 400 and
above, `-i`/`-I` print headers. `wget` saves to the URL's file name unless `-O FILE` (or `-O -` to
print) and fails on non-2xx responses. Long forms such as `--silent`, `--output` and `--header` work.

## Limits

File access follows the runtime path policy. Commands share the job's memory budget, deadline and
cancellation. `sleep`, `ping` (about a second per request), `nc`, `curl`, `wget` and DNS lookups
block the job while they wait, so give `lua_exec` a matching timeout.
