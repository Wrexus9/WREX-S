#!/usr/bin/env python3
"""Review an exact, pinned GitHub artifact without running its contents.

This developer-only scan uses ClamAV as one source of evidence. A passing
result is not an installation/release authorization or a safety guarantee.
"""
from __future__ import annotations

import argparse
from dataclasses import asdict, dataclass
from datetime import datetime, timedelta, timezone
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import subprocess
import sys
import unicodedata
import zipfile

MAX_MEMBERS = 50_000
MAX_FILE_BYTES = 512 * 1024**2
MAX_TOTAL_BYTES = 2 * 1024**3
MAX_DB_AGE = timedelta(days=7)
LIMITATION = (
    "No detections reported by this scan only; not malware clearance or "
    "authorization to execute, install, or release. Independent assessment "
    "of any browser/endpoint warning is still required."
)


class ReviewError(ValueError):
    """A missing, contradictory, or unsafe piece of evidence."""


def require(condition: bool, message: str) -> None:
    # Do not rely on Python's optimizable assert for review gates.
    if not condition:
        raise ReviewError(message)


@dataclass(frozen=True)
class ArtifactIdentity:
    repository: str
    repository_id: int
    workflow_id: int
    run_id: int
    artifact_id: int
    artifact_name: str
    source_sha: str
    sha256: str
    size: int

    def validate(self) -> None:
        require(bool(re.fullmatch(r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+", self.repository)),
                "Invalid pinned repository")
        require(all(p not in (".", "..") for p in self.repository.split("/")),
                "Invalid repository segments")
        require(min(self.repository_id, self.workflow_id, self.run_id, self.artifact_id) > 0,
                "Repository, workflow, build run and artifact IDs must be positive")
        require(self.artifact_name == f"WREX-S-Windows-x64-{self.source_sha}",
                "Expected release artifact name, not diagnostic evidence")
        require(bool(re.fullmatch(r"[0-9a-f]{40}", self.source_sha)),
                "Expected a full lowercase 40-character Git SHA")
        require(bool(re.fullmatch(r"[0-9a-f]{64}", self.sha256)),
                "Expected a full lowercase SHA-256")
        require(0 < self.size <= MAX_FILE_BYTES, "Archive size violates review limits")


def verify_build_run(run: dict, identity: ArtifactIdentity) -> None:
    """Require the exact successfully completed native release build workflow."""
    identity.validate()
    require(isinstance(run, dict), "Build run metadata is not an object")
    expected = {
        "id": identity.run_id,
        "workflow_id": identity.workflow_id,
        "head_sha": identity.source_sha,
        "status": "completed",
        "conclusion": "success",
        "url": f"https://api.github.com/repos/{identity.repository}/actions/runs/{identity.run_id}",
    }
    for key, value in expected.items():
        require(type(run.get(key)) is type(value) and run.get(key) == value,
                f"Build run missing pinned successful {key}")
    for key in ("repository", "head_repository"):
        owner = run.get(key)
        require(isinstance(owner, dict) and owner.get("full_name") == identity.repository
                and type(owner.get("id")) is int and owner.get("id") == identity.repository_id,
                f"Build run has mismatched {key}")


def verify_metadata(info: dict, identity: ArtifactIdentity) -> None:
    """Require metadata fetched from the authenticated, exact repository endpoint."""
    identity.validate()
    require(isinstance(info, dict), "Metadata is not an object")
    run = info.get("workflow_run")
    require(isinstance(run, dict), "Missing artifact workflow-run evidence")
    endpoint = f"https://api.github.com/repos/{identity.repository}/actions/artifacts/{identity.artifact_id}"
    expected = {
        "id": identity.artifact_id,
        "name": identity.artifact_name,
        "size_in_bytes": identity.size,
        "url": endpoint,
        "archive_download_url": endpoint + "/zip",
        "digest": "sha256:" + identity.sha256,
        "expired": False,
    }
    expected_run = {
        "id": identity.run_id,
        "repository_id": identity.repository_id,
        "head_repository_id": identity.repository_id,
        "head_sha": identity.source_sha,
    }
    for actual, pinned in ((info, expected), (run, expected_run)):
        for key, value in pinned.items():
            require(type(actual.get(key)) is type(value) and actual.get(key) == value,
                    f"Artifact metadata does not match pinned {key}")


def _file_digest(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as data:
        for chunk in iter(lambda: data.read(1024**2), b""):
            digest.update(chunk)
    return digest.hexdigest()


def verify_archive(path: Path, identity: ArtifactIdentity) -> None:
    identity.validate()
    require(path.is_file() and not path.is_symlink(), "Artifact must be a regular local file")
    require(path.stat().st_size == identity.size, "Downloaded ZIP byte count mismatch")
    require(_file_digest(path) == identity.sha256, "Downloaded ZIP SHA-256 mismatch")


def _member_parts(entry: zipfile.ZipInfo) -> tuple[str, ...]:
    raw = entry.orig_filename  # filename may have been truncated at NUL by zipfile
    names = raw[:-1] if raw.endswith("/") else raw
    parts = tuple(names.split("/"))
    reserved = {"CON", "PRN", "AUX", "NUL",
                *(f"COM{i}" for i in range(1, 10)), *(f"LPT{i}" for i in range(1, 10))}
    require(raw == entry.filename and bool(names) and "\\" not in raw
            and ":" not in raw and all(ord(c) >= 32 and ord(c) != 127 for c in raw),
            "Invalid archive member path")
    for part in parts:
        require(part not in ("", ".", "..") and not part.endswith((" ", "."))
                and part.split(".")[0].upper() not in reserved,
                f"Unsafe archive member segment {part!r}")
    require(len(parts) <= 64 and len(raw.encode("utf-8")) <= 1024,
            "Archive member path too long")
    return parts


def extract_archive(archive_path: Path, dest: Path) -> dict[Path, int]:
    """Extract regular files only, with collision, size, and ZIP CRC checks."""
    require(not dest.exists(), "Extraction directory already exists")
    dest.mkdir(mode=0o700)
    expected: dict[Path, int] = {}
    seen: set[str] = set()
    # Include implicit directories; reject case/Unicode conflicts in prefixes too.
    prefixes: dict[str, tuple[tuple[str, ...], bool]] = {}
    total = 0
    with zipfile.ZipFile(archive_path) as archive:
        entries = archive.infolist()
        require(0 < len(entries) <= MAX_MEMBERS, "Invalid archive member count")
        for entry in entries:
            parts = _member_parts(entry)
            is_dir = entry.is_dir()
            kind = stat.S_IFMT(entry.external_attr >> 16)
            require(kind in (0, stat.S_IFDIR if is_dir else stat.S_IFREG),
                    "Archive contains nonregular file or inconsistent directory type")
            require(not (entry.flag_bits & 1), "Encrypted archive member")
            require(0 <= entry.file_size <= MAX_FILE_BYTES, "Archive file-size limit exceeded")
            total += entry.file_size
            require(total <= MAX_TOTAL_BYTES, "Archive extraction-size limit exceeded")
            for length in range(1, len(parts) + 1):
                prefix = parts[:length]
                key = unicodedata.normalize("NFC", "/".join(prefix)).casefold()
                spec = (prefix, is_dir if length == len(parts) else True)
                require(prefixes.get(key, spec) == spec,
                        "Archive contains colliding paths or directory/file conflicts")
                prefixes[key] = spec
            require(key not in seen, "Duplicate archive member")
            seen.add(key)
            if is_dir:
                require(entry.file_size == 0 and entry.CRC == 0, "Directory contains data")
                continue
            path = dest.joinpath(*parts)
            path.parent.mkdir(parents=True, exist_ok=True)
            written = 0
            with archive.open(entry) as src, path.open("xb") as out:
                for chunk in iter(lambda: src.read(1024**2), b""):
                    written += len(chunk)
                    require(written <= entry.file_size, "Archive member size exceeded")
                    out.write(chunk)
            # ZipExtFile validates CRC when fully read, including empty members.
            require(written == entry.file_size, "Extracted member size mismatch")
            path.chmod(0o600)
            expected[path] = written
    require(bool(expected), "Archive has no files")
    return expected


def check_inventory(expected: dict[Path, int], root: Path) -> None:
    """Independently verify all extracted paths and sizes, including empty files."""
    found = {}
    for path in root.rglob("*"):
        require(not path.is_symlink(), "Unexpected symbolic link in extraction directory")
        if path.is_dir():
            continue
        require(path.is_file(), "Unexpected nonregular extracted entry")
        found[path] = path.stat().st_size
    require(found == expected, "Unexpected or changed file inventory")


def verify_signature_version(version: str, now: datetime | None = None) -> str:
    """Reject missing or stale dated ClamAV signatures after official refresh."""
    match = re.fullmatch(r"ClamAV [^/\s]+/(\d+)/(.+)", version.strip())
    require(match is not None, "Missing ClamAV dated database version")
    try:
        timestamp = datetime.strptime(match.group(2), "%a %b %d %H:%M:%S %Y").replace(tzinfo=timezone.utc)
    except ValueError as e:
        raise ReviewError("ClamAV signature date cannot be verified") from e
    age = (now or datetime.now(timezone.utc)) - timestamp
    require(-timedelta(hours=1) <= age <= MAX_DB_AGE,
            "ClamAV signature database timestamp is stale or invalid")
    return timestamp.isoformat()


def verify_scan_log(text: str, expected: dict[Path, int], status: int) -> dict:
    """Fail closed on detection, limits, errors, missing or duplicate per-file results."""
    require(status == 0, f"ClamAV returned nonzero exit code {status}")
    expected_paths = {str(path): size for path, size in expected.items()}
    results: dict[str, str] = {}
    for line in text.splitlines():
        # Do not silently ignore unexpected failure outcomes.
        require(not line.endswith((" FOUND", " ERROR")), "ClamAV reported a detection or error")
        path, sep, outcome = line.rpartition(": ")
        if sep and path in expected_paths:
            require(path not in results, "Duplicate scanner per-file result")
            results[path] = outcome

    empty = []
    nonempty = 0
    unaccounted = []
    for path, size in expected_paths.items():
        observed = results.get(path)
        if size == 0 and observed in (None, "Empty file", "OK"):
            # Empty files may be omitted from ClamAV's scan count. Only permit
            # that if the independent inventory confirms zero bytes on disk.
            require(Path(path).stat().st_size == 0, "Empty file changed during review")
            empty.append(path)
        elif size > 0 and observed == "OK":
            nonempty += 1
        else:
            unaccounted.append(path)
    require(not unaccounted, f"{len(unaccounted)} nonempty/invalid results unaccounted for")
    scanned = re.findall(r"^Scanned files:\s*(\d+)\s*$", text, re.M)
    infected = re.findall(r"^Infected files:\s*(\d+)\s*$", text, re.M)
    errors = re.findall(r"^Total errors:\s*(\d+)\s*$", text, re.M)
    require(len(scanned) == 1 and int(scanned[0]) >= nonempty,
            "Scan summary does not cover every nonempty file")
    require(infected == ["0"] and all(n == "0" for n in errors),
            "Scan summary missing or contains detections/errors")
    return {
        "nonempty_ok": nonempty,
        "verified_empty": len(empty),
        "scan_reported_files": int(scanned[0]),
        "detections": 0,
        "unaccounted": 0,
    }


def review(identity: ArtifactIdentity, metadata: Path, build_run_metadata: Path, archive: Path, work: Path) -> dict:
    """Run the trusted scanner against pinned bytes; never execute extracted files."""
    verify_build_run(json.loads(build_run_metadata.read_text(encoding="utf-8")), identity)
    verify_metadata(json.loads(metadata.read_text(encoding="utf-8")), identity)
    # Parent workflow supplies a new private, clean directory. A previous
    # report cannot accidentally be mistaken for this scan's output.
    verify_archive(archive, identity)
    archive = archive.resolve()
    work = work.resolve()
    work.mkdir(mode=0o700)  # deliberately fails if the review directory exists
    payload = work / "payload"
    expected = extract_archive(archive, payload)
    check_inventory(expected, payload)
    env = {**os.environ, "LC_ALL": "C", "TZ": "UTC"}
    version = subprocess.run(["clamscan", "--version"], check=True, text=True,
                             capture_output=True, env=env, timeout=60).stdout.strip()
    signature_date = verify_signature_version(version)
    # Scan the exact ZIP as well as each extracted file, reporting each
    # nonempty file independently. Scan recursion and resource limits alert.
    with (work / "scan.log").open("x", encoding="utf-8") as log:
        result = subprocess.run([
            "clamscan", "--recursive", "--disable-cache", "--official-db-only=yes",
            "--alert-exceeds-max=yes", "--alert-encrypted=yes",
            "--max-filesize=512M", "--max-scansize=2048M", "--max-files=50000",
            "--max-recursion=32", "--max-scantime=300000", str(archive), str(payload),
        ], env=env, cwd=work, stdout=log, stderr=subprocess.STDOUT, timeout=30*60)
    check_inventory(expected, payload)
    verify_archive(archive, identity)
    inventory = {archive: identity.size, **expected}
    coverage = verify_scan_log((work / "scan.log").read_text(encoding="utf-8", errors="strict"),
                               inventory, result.returncode)
    report = {
        "schema": "wrex-artifact-scan-v1",
        "identity": asdict(identity),
        "status": "no_detections_reported",
        "authorization": False,
        "limitations": LIMITATION,
        "scanner": version,
        "signature_date_utc": signature_date,
        "extracted_files": len(expected),
        "extracted_bytes": sum(expected.values()),
        "coverage": coverage,
    }
    (work / "review.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    return report


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repository", required=True)
    parser.add_argument("--repository-id", type=int, required=True)
    parser.add_argument("--workflow-id", type=int, required=True)
    parser.add_argument("--run-id", type=int, required=True)
    parser.add_argument("--artifact-id", type=int, required=True)
    parser.add_argument("--artifact-name", required=True)
    parser.add_argument("--source-sha", required=True)
    parser.add_argument("--sha256", required=True)
    parser.add_argument("--size", type=int, required=True)
    parser.add_argument("--metadata", type=Path, required=True)
    parser.add_argument("--build-run-metadata", type=Path, required=True)
    parser.add_argument("--archive", type=Path)
    parser.add_argument("--work", type=Path)
    parser.add_argument("--metadata-only", action="store_true",
                        help="Verify exact metadata before downloading the ZIP; not a scan")
    args = parser.parse_args()
    identity = ArtifactIdentity(**{k: getattr(args, k) for k in ArtifactIdentity.__dataclass_fields__})
    try:
        if args.metadata_only:
            verify_build_run(json.loads(args.build_run_metadata.read_text(encoding="utf-8")), identity)
            verify_metadata(json.loads(args.metadata.read_text(encoding="utf-8")), identity)
            print("Pinned artifact metadata verified; no scan performed.")
        else:
            require(args.archive is not None and args.work is not None, "--archive and --work required")
            print(json.dumps(review(identity, args.metadata, args.build_run_metadata, args.archive, args.work), indent=2))
        return 0
    except (ReviewError, OSError, ValueError, RuntimeError, zipfile.BadZipFile, subprocess.SubprocessError) as error:
        # Report failures, not a success record. Refrain from printing scan log
        # or raw untrusted artifact filenames as GitHub workflow commands.
        print(json.dumps({"status": "review_failed", "authorization": False,
                          "reason": str(error), "action": "Do not run or release this package."}),
              file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
