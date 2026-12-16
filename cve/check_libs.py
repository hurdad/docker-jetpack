#!/usr/bin/env python3
"""Looks up the libraries that Dockerfile.jp6.l4t-cuda compiles in the OSV database.

Image scanners only know Ubuntu's packages. Exits with 1 if a library has a known CVE.
The versions are read from the Dockerfile; git tells which commits they and their submodules are.

  check_libs.py [Dockerfile]
"""

import json
import pathlib
import re
import subprocess
import sys
import tempfile
import urllib.request

DOCKERFILE = pathlib.Path(__file__).resolve().parent.parent / "Dockerfile.jp6.l4t-cuda"
GITHUB = "https://github.com/"

# Repository, and how its version is written in the Dockerfile -> its tag.
LIBRARIES = {
    "jemalloc/jemalloc": (r"jemalloc/archive/refs/tags/([\d.]+)\.tar", "{}"),
    "fmtlib/fmt": (r"fmt/archive/refs/tags/([\d.]+)\.tar", "{}"),
    "gabime/spdlog": (r"spdlog/archive/refs/tags/v([\d.]+)\.tar", "v{}"),
    "google/googletest": (r"googletest/archive/refs/tags/v([\d.]+)\.tar", "v{}"),
    "abseil/abseil-cpp": (r"abseil-cpp/archive/refs/tags/([\d.]+)\.tar", "{}"),
    "protocolbuffers/protobuf": (r"protobuf/releases/download/v([\d.]+)/", "v{}"),
    "grpc/grpc": (r"--branch v([\d.]+) https://github.com/grpc/grpc", "v{}"),
    "c-ares/c-ares": (r"cares fetch --depth 1 origin tag v([\d.]+)", "v{}"),  # replaces gRPC's
    "aws/aws-sdk-cpp": (r"--branch ([\d.]+) https://github.com/aws/aws-sdk-cpp", "{}"),
    "xtensor-stack/xsimd": (r"xsimd/archive/refs/tags/([\d.]+)\.tar", "{}"),
    "apache/arrow": (r"apache-arrow-([\d.]+)\.tar", "apache-arrow-{}"),
    "open-telemetry/opentelemetry-cpp": (r"--branch v([\d.]+) https://github.com/open-telemetry", "v{}"),
}
# The submodules that end up in the images. gRPC gets the rest from us or from Ubuntu.
GRPC_SUBMODULES = ("third_party/re2",)
# s2n and aws-c-cal use Ubuntu's OpenSSL instead.
AWS_NOT_USED = ("crt/aws-lc",)


def git(*args):
    return subprocess.run(["git", *args], check=True, capture_output=True, text=True).stdout


def tag_commit(repo, tag):
    lines = git("ls-remote", GITHUB + repo, f"refs/tags/{tag}", f"refs/tags/{tag}^{{}}").split("\n")
    commits = [line.split()[0] for line in lines if line]
    if not commits:
        sys.exit(f"{repo} has no tag {tag}")
    return commits[-1]  # of an annotated tag, the commit is the last


def submodules(repo, commit):
    with tempfile.TemporaryDirectory() as directory:
        git("init", "-q", directory)
        git("-C", directory, "fetch", "-q", "--depth=1", "--filter=blob:none", GITHUB + repo, commit)
        tree = git("-C", directory, "ls-tree", "-r", "FETCH_HEAD")
    entries = (line.split(maxsplit=3) for line in tree.splitlines())
    return {path: sha for _, kind, sha, path in entries if kind == "commit"}


def cves(commit):
    body = json.dumps({"commit": commit}).encode()
    request = urllib.request.Request("https://api.osv.dev/v1/query", body, {"Content-Type": "application/json"})
    with urllib.request.urlopen(request, timeout=60) as response:
        return json.load(response).get("vulns", [])


def main():
    path = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else DOCKERFILE
    dockerfile = path.read_text()
    found = []
    for repo, (pattern, tag) in LIBRARIES.items():
        versions = set(re.findall(pattern, dockerfile))
        if len(versions) != 1:
            sys.exit(f"{repo}: expected one version in {path}, found {sorted(versions)}")
        version = versions.pop()
        commit = tag_commit(repo, tag.format(version))
        found.append((repo, version, commit))
        if repo == "grpc/grpc":
            inside = submodules(repo, commit)
            found += [(f"{repo}: {path}", inside[path][:10], inside[path]) for path in GRPC_SUBMODULES]
        if repo == "aws/aws-sdk-cpp":
            crt = submodules(repo, commit)["crt/aws-crt-cpp"]
            found.append((f"{repo}: aws-crt-cpp", crt[:10], crt))
            for path, sha in submodules("awslabs/aws-crt-cpp", crt).items():
                if path not in AWS_NOT_USED:
                    found.append((f"{repo}: {path.removeprefix('crt/')}", sha[:10], sha))

    bad = 0
    print("| Library | Version | Known CVEs |\n|---|---|---|")
    for name, version, commit in found:
        known = cves(commit)
        bad += len(known)
        text = "<br>".join(
            f"[{v['id']}](https://osv.dev/{v['id']}) {(v.get('summary') or '').replace('|', ' ')}".strip() for v in known
        )
        print(f"| {name} | {version} | {text or 'none'} |")
    print(f"\n{bad} known CVEs in the compiled libraries")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
