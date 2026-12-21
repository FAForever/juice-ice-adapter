#!/usr/bin/env python3
"""Automated documentation checks following perfect-docs."""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DOCS = ROOT / "docs"
URLS_FILE = DOCS / "urls.txt"

DOC_PAGES = [
    DOCS / "README.md",
    DOCS / "quickstart-cli.md",
    DOCS / "quickstart-cpp.md",
    DOCS / "learn.md",
    DOCS / "guides" / "test-with-bridge.md",
    DOCS / "guides" / "force-relay.md",
    DOCS / "reference.md",
]


def github_slug(heading: str) -> str:
    s = heading.strip().lower()
    s = re.sub(r"[^\w\s-]", "", s)
    s = s.replace(" ", "-")
    return s


def extract_headings(path: Path) -> set[str]:
    anchors: set[str] = set()
    counts: dict[str, int] = {}
    in_code = False
    for line in path.read_text(encoding="utf-8").splitlines():
        if line.strip().startswith("```"):
            in_code = not in_code
            continue
        if in_code:
            continue
        m = re.match(r"^(#{1,6})\s+(.+?)\s*$", line)
        if m:
            base = github_slug(m.group(2))
            idx = counts.get(base, 0)
            counts[base] = idx + 1
            anchors.add(base if idx == 0 else f"{base}-{idx}")
    return anchors


def extract_reference_entries(ref_path: Path) -> dict[str, str]:
    """Return {entry_name: section_text} for every ### entry in reference.md."""
    lines = ref_path.read_text(encoding="utf-8").splitlines()
    entries: dict[str, list[str]] = {}
    current: str | None = None
    in_code = False
    for line in lines:
        if line.strip().startswith("```"):
            in_code = not in_code
        if not in_code:
            m3 = re.match(r"^###\s+(.+?)\s*$", line)
            m2 = re.match(r"^##\s+(.+?)\s*$", line)
            if m2:
                current = None
            elif m3:
                current = m3.group(1).strip()
                entries[current] = []
                continue
        if current is not None:
            entries[current].append(line)
    return {k: "\n".join(v) for k, v in entries.items()}


def check_links(page_anchors: dict[Path, set[str]]) -> list[str]:
    errors: list[str] = []
    link_re = re.compile(r"\[[^\]]*\]\(([^)]+)\)")
    for page in DOC_PAGES:
        lines = page.read_text(encoding="utf-8").splitlines()
        in_code = False
        for lineno, line in enumerate(lines, 1):
            if line.strip().startswith("```"):
                in_code = not in_code
                continue
            if in_code:
                continue
            for m in link_re.finditer(line):
                target = m.group(1).strip()
                if target.startswith(("http://", "https://", "mailto:")):
                    continue
                if "#" in target:
                    rel_file, anchor = target.split("#", 1)
                else:
                    rel_file, anchor = target, ""
                dest = (page.parent / rel_file).resolve() if rel_file else page.resolve()
                if not dest.exists():
                    errors.append(f"{page.relative_to(ROOT)}:{lineno}: broken file link '{target}'")
                    continue
                if anchor:
                    anchors = page_anchors.get(dest)
                    if anchors is None:
                        anchors = extract_headings(dest)
                        page_anchors[dest] = anchors
                    if anchor not in anchors:
                        errors.append(
                            f"{page.relative_to(ROOT)}:{lineno}: broken anchor '#{anchor}' in '{target}'"
                        )
    return errors


def check_coverage(entries: dict[str, str]) -> list[str]:
    errors: list[str] = []

    # 1. CLI flags from Bridge.cpp ParseBridgeArgs
    bridge_cpp = (ROOT / "src" / "bridge" / "Bridge.cpp").read_text(encoding="utf-8")
    m_args = re.search(
        r"BridgeOptions ParseBridgeArgs\(.*?\n  \}", bridge_cpp, re.DOTALL
    )
    cli_flags = set(re.findall(r'arg == "(--[a-z-]+)"', m_args.group(0))) if m_args else set()
    for flag in sorted(cli_flags):
        if flag not in entries:
            errors.append(f"Coverage: CLI flag '{flag}' (from Bridge.cpp ParseBridgeArgs) missing from docs/reference.md")

    # 2. JSON-RPC methods from RpcProtocol.cpp HandleLine
    rpc_cpp = (ROOT / "src" / "bridge" / "RpcProtocol.cpp").read_text(encoding="utf-8")
    rpc_methods = set(re.findall(r'method == "([A-Za-z0-9_]+)"', rpc_cpp))
    for method in sorted(rpc_methods):
        if method not in entries:
            errors.append(f"Coverage: JSON-RPC method '{method}' missing from docs/reference.md")

    # 3. JSON-RPC notifications from RpcProtocol.cpp Notify(...)
    rpc_notifs = set(re.findall(r'Notify\("([A-Za-z0-9_]+)"', rpc_cpp))
    for notif in sorted(rpc_notifs):
        if notif not in entries:
            errors.append(f"Coverage: JSON-RPC notification '{notif}' missing from docs/reference.md")

    # 4. Every entry in reference.md must exist in source
    headers_text = "\n".join(
        p.read_text(encoding="utf-8")
        for p in [
            ROOT / "src" / "bridge" / "Bridge.h",
            ROOT / "src" / "bridge" / "RpcProtocol.h",
            ROOT / "src" / "bridge" / "GpgNet.h",
            ROOT / "src" / "bridge" / "PeerSession.h",
            ROOT / "src" / "netlink" / "IceAgent.h",
            ROOT / "src" / "netlink" / "Signal.h",
        ]
    )
    known_non_cpp = cli_flags | rpc_methods | rpc_notifs
    for entry_name in entries:
        if entry_name in known_non_cpp:
            continue
        if not re.search(rf"\b{re.escape(entry_name)}\b", headers_text):
            errors.append(
                f"Coverage: reference entry '{entry_name}' not found in public headers, CLI flags (scanned from Bridge.cpp ParseBridgeArgs), or RPC methods"
            )
    return errors


def check_cross_links(entries: dict[str, str]) -> list[str]:
    errors: list[str] = []

    # Every Reference entry must link to learn.md
    for name, body in entries.items():
        if "learn.md#" not in body:
            errors.append(
                f"Cross-link: Reference entry '{name}' has no link to learn.md#<concept> (e.g. 'See [Bridge](learn.md#bridge).')"
            )

    # Every inline-code export mention in Learn and Guides must link to reference.md#<anchor>
    export_names = set(entries.keys())
    linked_code_re = re.compile(r"\[`([^`]+)`\]\([^)]*reference\.md#[^)]+\)")
    bare_code_re = re.compile(r"`([^`]+)`")

    check_pages = [
        DOCS / "quickstart-cli.md",
        DOCS / "quickstart-cpp.md",
        DOCS / "learn.md",
        DOCS / "guides" / "test-with-bridge.md",
        DOCS / "guides" / "force-relay.md",
    ]
    for page in check_pages:
        lines = page.read_text(encoding="utf-8").splitlines()
        in_code = False
        for lineno, line in enumerate(lines, 1):
            if line.strip().startswith("```"):
                in_code = not in_code
                continue
            if in_code:
                continue
            scrubbed = linked_code_re.sub("", line)
            for m in bare_code_re.finditer(scrubbed):
                token = m.group(1)
                if token in export_names:
                    errors.append(
                        f"Cross-link: {page.relative_to(ROOT)}:{lineno}: bare export `{token}` must link to reference.md#{github_slug(token)}"
                    )
    return errors


def build_url_list(page_anchors: dict[Path, set[str]]) -> list[str]:
    urls: list[str] = []
    for page in DOC_PAGES:
        rel = page.relative_to(DOCS).as_posix()
        urls.append(rel)
        for anchor in sorted(page_anchors[page]):
            urls.append(f"{rel}#{anchor}")
    return urls


def check_urls(page_anchors: dict[Path, set[str]], update: bool) -> list[str]:
    current = build_url_list(page_anchors)
    if update:
        URLS_FILE.write_text("\n".join(current) + "\n", encoding="utf-8")
        return []
    if not URLS_FILE.exists():
        return ["URLs: docs/urls.txt does not exist (run with --update-urls)"]
    committed = set(URLS_FILE.read_text(encoding="utf-8").splitlines())
    missing = sorted(committed - set(current))
    if missing:
        return [
            f"Redirects: URL '{u}' left docs/urls.txt without redirect/alias"
            for u in missing
        ]
    return []


def check_cpp_examples() -> list[str]:
    """Compile every standalone C++ example block (with int main) against native_ice_core."""
    errors: list[str] = []
    build_lib_dir = ROOT / "build" / "windows-x64-release"
    if not build_lib_dir.exists():
        return ["Examples: build/windows-x64-release not found; build the project first"]

    cpp_blocks: list[tuple[Path, int, str]] = []
    for page in DOC_PAGES:
        if page == DOCS / "reference.md":
            continue
        lines = page.read_text(encoding="utf-8").splitlines()
        in_cpp = False
        start_line = 0
        buf: list[str] = []
        for lineno, line in enumerate(lines, 1):
            stripped = line.strip()
            if not in_cpp and stripped == "```cpp":
                in_cpp = True
                start_line = lineno + 1
                buf = []
            elif in_cpp and stripped == "```":
                in_cpp = False
                code = "\n".join(buf)
                if "int main(" in code:
                    cpp_blocks.append((page, start_line, code))
            elif in_cpp:
                buf.append(line)

    if not cpp_blocks:
        return ["Examples: no C++ main() examples found"]

    with tempfile.TemporaryDirectory() as tmp:
        tmp_path = Path(tmp)
        cmake_lines = [
            "cmake_minimum_required(VERSION 3.24)",
            "project(docs_examples LANGUAGES CXX)",
            "set(CMAKE_CXX_STANDARD 20)",
            "set(CMAKE_CXX_STANDARD_REQUIRED ON)",
            "if(MSVC)",
            '  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")',
            "endif()",
        ]
        include_dirs = [
            (ROOT / "src").as_posix(),
            (build_lib_dir / "_deps" / "nlohmann_json-src" / "include").as_posix(),
        ]
        for idx, (page, lineno, code) in enumerate(cpp_blocks):
            src_file = tmp_path / f"ex_{idx}.cpp"
            src_file.write_text(code + "\n", encoding="utf-8")
            cmake_lines.append(f"add_executable(ex_{idx} {src_file.as_posix()})")
            cmake_lines.append(f"target_include_directories(ex_{idx} PRIVATE {' '.join(include_dirs)})")
            cmake_lines.append(
                f"target_link_libraries(ex_{idx} PRIVATE "
                f"{(build_lib_dir / 'Release' / 'native_ice_core.lib').as_posix()} "
                f"{(build_lib_dir / '_deps' / 'libjuice-build' / 'Release' / 'juice-static.lib').as_posix()} "
                "ws2_32 winmm bcrypt iphlpapi)"
            )

        (tmp_path / "CMakeLists.txt").write_text("\n".join(cmake_lines) + "\n", encoding="utf-8")
        ex_build = tmp_path / "build"
        cfg = subprocess.run(
            ["cmake", "-S", str(tmp_path), "-B", str(ex_build)],
            capture_output=True,
            text=True,
        )
        if cfg.returncode != 0:
            return [f"Examples: CMake configure failed:\n{cfg.stdout}\n{cfg.stderr}"]

        bld = subprocess.run(
            ["cmake", "--build", str(ex_build), "--config", "Release"],
            capture_output=True,
            text=True,
        )
        if bld.returncode != 0:
            errors.append(f"Examples: C++ example compilation failed:\n{bld.stdout}\n{bld.stderr}")

    return errors


def check_no_local_paths() -> list[str]:
    """Reject machine-local file:// URIs and Windows drive paths in Markdown files."""
    errors: list[str] = []
    local_path_re = re.compile(r"file:///|[A-Za-z]:\\")
    tracked = subprocess.run(
        ["git", "-C", str(ROOT), "ls-files", "*.md"],
        capture_output=True,
        text=True,
    )
    untracked = subprocess.run(
        ["git", "-C", str(ROOT), "ls-files", "--others", "--exclude-standard", "*.md"],
        capture_output=True,
        text=True,
    )
    if tracked.returncode == 0:
        paths = tracked.stdout.splitlines() + (untracked.stdout.splitlines() if untracked.returncode == 0 else [])
        md_files = [ROOT / line for line in dict.fromkeys(paths) if line.strip()]
    else:
        md_files = [
            p for p in ROOT.rglob("*.md")
            if not any(part in {".git", "build", ".agents"} for part in p.parts)
        ]
    for md in md_files:
        if not md.exists():
            continue
        for lineno, line in enumerate(md.read_text(encoding="utf-8").splitlines(), 1):
            m = local_path_re.search(line)
            if m:
                errors.append(
                    f"LocalPath: {md.relative_to(ROOT)}:{lineno}: machine-local path '{m.group(0)}' is not allowed"
                )
    return errors


def check_cmake_patches() -> list[str]:
    """Verify every cmake/patches/*.patch is referenced in CMakeLists.txt and parses cleanly."""
    errors: list[str] = []
    patches_dir = ROOT / "cmake" / "patches"
    if not patches_dir.exists():
        return []
    cmake_text = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    for patch in sorted(patches_dir.glob("*.patch")):
        if patch.name not in cmake_text:
            errors.append(f"Patches: {patch.relative_to(ROOT).as_posix()} is not referenced in CMakeLists.txt")
        res = subprocess.run(
            ["git", "-C", str(ROOT), "apply", "--stat", str(patch)],
            capture_output=True,
            text=True,
        )
        if res.returncode != 0:
            detail = (res.stderr or res.stdout).strip()
            errors.append(f"Patches: {patch.relative_to(ROOT).as_posix()} failed 'git apply --stat': {detail}")
    return errors


def check_dependency_versions() -> list[str]:
    """Verify FetchContent dependency tags in CMakeLists.txt match README.md and THIRD_PARTY_NOTICES.md."""
    errors: list[str] = []
    cmake_text = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    readme_text = (ROOT / "README.md").read_text(encoding="utf-8")
    notices_text = (ROOT / "THIRD_PARTY_NOTICES.md").read_text(encoding="utf-8")

    deps = ("libjuice", "nlohmann_json", "googletest")
    for dep in deps:
        m = re.search(
            rf"FetchContent_Declare\(\s*{dep}\b.*?GIT_TAG\s+([^\s)]+)",
            cmake_text,
            re.DOTALL,
        )
        if not m:
            errors.append(f"Versions: could not find GIT_TAG for {dep} in CMakeLists.txt")
            continue
        tag = m.group(1)
        if tag not in readme_text:
            errors.append(f"Versions: README.md does not mention {dep} {tag} from CMakeLists.txt")
        if tag not in notices_text:
            errors.append(f"Versions: THIRD_PARTY_NOTICES.md does not mention {dep} {tag} from CMakeLists.txt")
    return errors


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--update-urls", action="store_true")
    parser.add_argument("--compile-examples", action="store_true")
    args = parser.parse_args()

    page_anchors = {p.resolve(): extract_headings(p) for p in DOC_PAGES}
    entries = extract_reference_entries(DOCS / "reference.md")

    errors: list[str] = []
    errors.extend(check_links(page_anchors))
    errors.extend(check_coverage(entries))
    errors.extend(check_cross_links(entries))
    errors.extend(check_urls(page_anchors, args.update_urls))
    errors.extend(check_no_local_paths())
    errors.extend(check_cmake_patches())
    errors.extend(check_dependency_versions())
    if args.compile_examples:
        errors.extend(check_cpp_examples())

    if errors:
        for err in errors:
            print(err, file=sys.stderr)
        return 1

    print(f"Docs OK: {len(DOC_PAGES)} pages, {len(entries)} reference entries verified.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
