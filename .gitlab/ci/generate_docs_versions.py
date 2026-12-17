#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
#
# SPDX-License-Identifier: Apache-2.0

"""
Discover protected branches and tags in GitLab, verify that their corresponding
Cloudflare Pages documentation deployments are reachable, and write version.json.
"""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
import datetime
import fnmatch
import json
import os
from pathlib import Path
import re
import sys
import time
from typing import Any, Dict, List, Optional, Tuple
from urllib.error import HTTPError, URLError
from urllib.parse import quote
from urllib.request import Request, urlopen

MAX_CF_ALIAS_LENGTH = 28
USER_AGENT = "esp-claw-docs-version-checker/1.0"
SEMVER_RE = re.compile(
    r"^v?(\d+)\.(\d+)\.(\d+)(?:-([0-9A-Za-z.-]+))?(?:\+[0-9A-Za-z.-]+)?$"
)
NAT_CHUNK_RE = re.compile(r"(\d+|\D+)")


def _log(msg: str) -> None:
    print(msg, file=sys.stderr)


def cf_branch_alias(ref: str) -> str:
    """Format and truncate a git ref according to Cloudflare Pages branch alias rules."""
    normalized = ref.strip().lower()
    normalized = re.sub(r"[^a-z0-9-]", "-", normalized)
    normalized = re.sub(r"-{2,}", "-", normalized)
    normalized = normalized.strip("-")
    if len(normalized) > MAX_CF_ALIAS_LENGTH:
        normalized = normalized[:MAX_CF_ALIAS_LENGTH].rstrip("-")
    return normalized


def build_version_url(
    ref: str,
    ref_type: str,
    production_url: str,
    versions_domain: str,
) -> Optional[str]:
    """Build the expected homepage URL for a branch or tag."""
    if ref_type == "branch" and ref == "master":
        return f"{production_url.rstrip('/')}/"

    alias = cf_branch_alias(ref)
    if not alias:
        _log(f"Warning: could not derive Cloudflare alias for {ref_type} '{ref}'; skipping")
        return None

    clean_domain = versions_domain.strip().removeprefix("https://").removeprefix("http://").strip("/")
    return f"https://{alias}.{clean_domain}/"


def _auth_headers() -> Dict[str, str]:
    private_token = (
        os.getenv("GITLAB_READ_API_TOKEN", "").strip()
        or os.getenv("GITLAB_API_TOKEN", "").strip()
    )
    if private_token:
        return {"PRIVATE-TOKEN": private_token}

    job_token = os.getenv("CI_JOB_TOKEN", "").strip()
    if job_token:
        return {"JOB-TOKEN": job_token}

    return {}


def _fetch_gitlab_paginated(
    api_url: str,
    path: str,
    headers: Dict[str, str],
    timeout: float,
) -> List[Dict[str, Any]]:
    items: List[Dict[str, Any]] = []
    page = "1"
    base = api_url.rstrip("/")

    while page:
        sep = "&" if "?" in path else "?"
        url = f"{base}{path}{sep}per_page=100&page={quote(page)}"
        req = Request(url, headers={"User-Agent": USER_AGENT, **headers})
        with urlopen(req, timeout=timeout) as resp:
            raw = resp.read().decode("utf-8")
            data = json.loads(raw)
            if not isinstance(data, list):
                raise RuntimeError(f"Expected list response from {url}")
            items.extend(data)
            next_page = (resp.headers.get("X-Next-Page") or "").strip()
            page = next_page if next_page and next_page != page else ""

    return items


def fetch_protected_refs(
    api_url: str,
    project_id: str,
    timeout: float = 10.0,
) -> List[Tuple[str, str]]:
    """Return a list of (ref, ref_type) tuples for all protected branches and tags."""
    headers = _auth_headers()
    encoded_project = quote(project_id, safe="")

    branches = _fetch_gitlab_paginated(
        api_url,
        f"/projects/{encoded_project}/repository/branches",
        headers,
        timeout,
    )
    protected_refs: List[Tuple[str, str]] = []
    seen: set[Tuple[str, str]] = set()

    for branch in branches:
        if branch.get("protected") is True:
            name = str(branch.get("name", "")).strip()
            if name and (name, "branch") not in seen:
                seen.add((name, "branch"))
                protected_refs.append((name, "branch"))

    tags = _fetch_gitlab_paginated(
        api_url,
        f"/projects/{encoded_project}/repository/tags",
        headers,
        timeout,
    )

    if tags and "protected" in tags[0]:
        for tag in tags:
            if tag.get("protected") is True:
                name = str(tag.get("name", "")).strip()
                if name and (name, "tag") not in seen:
                    seen.add((name, "tag"))
                    protected_refs.append((name, "tag"))
    elif tags:
        # Fallback if GitLab tag objects omit the `protected` boolean field
        rules = _fetch_gitlab_paginated(
            api_url,
            f"/projects/{encoded_project}/protected_tags",
            headers,
            timeout,
        )
        patterns = [str(rule.get("name", "")).strip() for rule in rules if rule.get("name")]
        for tag in tags:
            name = str(tag.get("name", "")).strip()
            if name and any(fnmatch.fnmatchcase(name, pattern) for pattern in patterns):
                if (name, "tag") not in seen:
                    seen.add((name, "tag"))
                    protected_refs.append((name, "tag"))

    return protected_refs


def check_url_reachable(
    url: str,
    timeout: float = 10.0,
    retries: int = 3,
    retry_delay: float = 3.0,
) -> bool:
    """Verify URL resolves (following redirects) to a 2xx HTML response."""
    attempts = max(1, retries)
    for attempt in range(1, attempts + 1):
        try:
            req = Request(url, headers={"User-Agent": USER_AGENT}, method="GET")
            with urlopen(req, timeout=timeout) as resp:
                status = getattr(resp, "status", 200)
                if 200 <= status < 300:
                    content_type = (resp.headers.get("Content-Type") or "").lower()
                    if content_type and "text/html" not in content_type:
                        _log(f"Unexpected Content-Type '{content_type}' for {url}")
                        return False
                    resp.read(512)
                    return True
        except HTTPError as err:
            if 500 <= err.code < 600 and attempt < attempts:
                time.sleep(retry_delay)
                continue
            _log(f"Probe failed for {url}: HTTP {err.code}")
            return False
        except (URLError, TimeoutError, OSError) as err:
            if attempt < attempts:
                time.sleep(retry_delay)
                continue
            _log(f"Probe failed for {url}: {err}")
            return False
    return False


def _reverse_natural_key(text: str) -> Tuple[Tuple[int, int, str], ...]:
    # Negate integer chunks and invert codepoints for descending natural sort
    chunks: List[Tuple[int, int, str]] = []
    for part in NAT_CHUNK_RE.findall(text.lower()):
        if part.isdigit():
            chunks.append((0, -int(part), ""))
        else:
            inverted = "".join(chr(0x10FFFF - ord(ch)) for ch in part)
            chunks.append((1, 0, inverted))
    return tuple(chunks)


def _prerelease_desc_key(pre: str) -> Tuple[Tuple[int, int, str], ...]:
    parts: List[Tuple[int, int, str]] = []
    for token in pre.split("."):
        if token.isdigit():
            parts.append((0, -int(token), ""))
        else:
            inverted = "".join(chr(0x10FFFF - ord(ch)) for ch in token.lower())
            parts.append((1, 0, inverted))
    return tuple(parts)


def _tag_sort_key(ref: str) -> Tuple[Any, ...]:
    match = SEMVER_RE.match(ref)
    if match:
        major = int(match.group(1))
        minor = int(match.group(2))
        patch = int(match.group(3))
        prerelease = match.group(4)
        # Stable releases (is_prerelease=0) rank ahead of prereleases (is_prerelease=1)
        if prerelease is None:
            return (0, -major, -minor, -patch, 0, ())
        return (0, -major, -minor, -patch, 1, _prerelease_desc_key(prerelease))
    return (1, _reverse_natural_key(ref))


def sort_versions(entries: List[Dict[str, str]]) -> List[Dict[str, str]]:
    """Sort versions with master first, tags descending, then other branches."""
    master: List[Dict[str, str]] = []
    tags: List[Dict[str, str]] = []
    branches: List[Dict[str, str]] = []

    for entry in entries:
        if entry["type"] == "branch" and entry["ref"] == "master":
            master.append(entry)
        elif entry["type"] == "tag":
            tags.append(entry)
        else:
            branches.append(entry)

    tags.sort(key=lambda item: _tag_sort_key(item["ref"]))
    branches.sort(key=lambda item: _reverse_natural_key(item["ref"]))
    return master + tags + branches


def collect_reachable_versions(
    protected_refs: List[Tuple[str, str]],
    production_url: str,
    versions_domain: str,
    timeout: float = 10.0,
    retries: int = 3,
    retry_delay: float = 3.0,
    workers: int = 8,
) -> List[Dict[str, str]]:
    """Build candidate URLs, warn on alias collisions, probe reachability, and sort."""
    candidates: List[Dict[str, str]] = []
    alias_owners: Dict[str, List[Tuple[str, str]]] = {}

    for ref, ref_type in protected_refs:
        url = build_version_url(ref, ref_type, production_url, versions_domain)
        if not url:
            continue
        if not (ref_type == "branch" and ref == "master"):
            alias = cf_branch_alias(ref)
            alias_owners.setdefault(alias, []).append((ref_type, ref))
        candidates.append({"ref": ref, "type": ref_type, "url": url})

    for alias, owners in alias_owners.items():
        if len(owners) > 1:
            owner_list = ", ".join(f"{t}:{r}" for t, r in owners)
            _log(
                f"Warning: Cloudflare Pages alias collision for '{alias}': {owner_list}"
            )

    if not candidates:
        return []

    reachable: List[Dict[str, str]] = []
    max_workers = max(1, min(workers, len(candidates)))
    with ThreadPoolExecutor(max_workers=max_workers) as pool:
        future_map = {
            pool.submit(
                check_url_reachable,
                item["url"],
                timeout,
                retries,
                retry_delay,
            ): item
            for item in candidates
        }
        for future in as_completed(future_map):
            item = future_map[future]
            try:
                ok = future.result()
            except Exception as err:
                _log(f"Probe exception for {item['url']}: {err}")
                ok = False
            if ok:
                _log(f"Reachable: [{item['type']}] {item['ref']} -> {item['url']}")
                reachable.append(item)
            else:
                _log(f"Unreachable (excluded): [{item['type']}] {item['ref']} -> {item['url']}")

    return sort_versions(reachable)


def parse_args(argv: Optional[List[str]] = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Generate version.json from reachable protected GitLab branches and tags."
    )
    parser.add_argument(
        "--output",
        default="version.json",
        help="Output JSON file path (default: version.json)",
    )
    parser.add_argument(
        "--production-url",
        default="https://esp-claw.com/",
        help="Production URL for master branch (default: https://esp-claw.com/)",
    )
    parser.add_argument(
        "--versions-domain",
        default="versions.esp-claw.com",
        help="Base wildcard domain for non-master versions (default: versions.esp-claw.com)",
    )
    parser.add_argument(
        "--timeout",
        type=float,
        default=10.0,
        help="HTTP timeout in seconds (default: 10)",
    )
    parser.add_argument(
        "--retries",
        type=int,
        default=3,
        help="Number of probe attempts per URL (default: 3)",
    )
    parser.add_argument(
        "--retry-delay",
        type=float,
        default=3.0,
        help="Delay in seconds between probe retries (default: 3.0)",
    )
    parser.add_argument(
        "--workers",
        type=int,
        default=8,
        help="Maximum concurrent URL probes (default: 8)",
    )
    parser.add_argument(
        "--api-url",
        default=os.getenv("CI_API_V4_URL", "").strip(),
        help="GitLab v4 API base URL (default: $CI_API_V4_URL)",
    )
    parser.add_argument(
        "--project-id",
        default=os.getenv("CI_PROJECT_ID", "").strip(),
        help="GitLab project ID or URL-encoded path (default: $CI_PROJECT_ID)",
    )
    return parser.parse_args(argv)


def main(argv: Optional[List[str]] = None) -> int:
    args = parse_args(argv)

    if not args.api_url:
        _log("Error: CI_API_V4_URL (or --api-url) is not set")
        return 1
    if not args.project_id:
        _log("Error: CI_PROJECT_ID (or --project-id) is not set")
        return 1

    try:
        protected_refs = fetch_protected_refs(
            args.api_url,
            args.project_id,
            timeout=args.timeout,
        )
    except Exception as err:
        _log(f"Error fetching protected refs from GitLab API: {err}")
        return 1

    _log(f"Found {len(protected_refs)} protected ref(s)")

    versions = collect_reachable_versions(
        protected_refs,
        production_url=args.production_url,
        versions_domain=args.versions_domain,
        timeout=args.timeout,
        retries=args.retries,
        retry_delay=args.retry_delay,
        workers=args.workers,
    )

    if not versions:
        _log("Error: no reachable documentation deployments found; refusing to write empty version.json")
        return 1

    payload = {
        "generated_at": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "versions": versions,
    }

    output_path = Path(args.output)
    output_path.parent.mkdir(parents=True, exist_ok=True)
    output_path.write_text(
        json.dumps(payload, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )
    _log(f"Wrote {len(versions)} reachable version(s) to {output_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
