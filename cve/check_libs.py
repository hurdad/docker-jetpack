#!/usr/bin/env python3
"""Looks up the libraries that Dockerfile.jp6.l4t-cuda compiles in the OSV database.

Image scanners only know Ubuntu's packages. Exits with 1 if a library has a known CVE.
The versions are read from the Dockerfile; git tells which commits they and their submodules are.
What Arrow and OpenTelemetry download while they build is read from their lists of versions.

  check_libs.py [Dockerfile]
"""

import concurrent.futures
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
    "jtv/libpqxx": (r"libpqxx/archive/refs/tags/([\d.]+)\.tar", "{}"),
}
# The submodules that end up in the images. gRPC gets the rest from us or from Ubuntu.
GRPC_SUBMODULES = {"third_party/re2": "google/re2"}
# s2n and aws-c-cal use Ubuntu's OpenSSL instead.
AWS_NOT_USED = ("crt/aws-lc",)
# Downloaded by Arrow's build: its name in cpp/thirdparty/versions.txt -> repository, and version -> tag.
# "ARROW_..._BUILD_VERSION=" in the Dockerfile replaces the version.
ARROW_DOWNLOADS = {
    "MIMALLOC": ("microsoft/mimalloc", "{}"),
    "RAPIDJSON": ("Tencent/rapidjson", "{}"),  # a commit, not a tag
    "SIMDJSON": ("simdjson/simdjson", "{}"),
    "URIPARSER": ("uriparser/uriparser", "uriparser-{}"),
}
# Downloaded by OpenTelemetry's build: its name in third_party_release, which has tags -> repository.
OTEL_DOWNLOADS = {
    "nlohmann-json": "nlohmann/json",
    "opentelemetry-proto": "open-telemetry/opentelemetry-proto",
}


def git(*args):
    return subprocess.run(["git", *args], check=True, capture_output=True, text=True).stdout


def tag_commit(repo, tag):
    lines = git("ls-remote", GITHUB + repo, f"refs/tags/{tag}", f"refs/tags/{tag}^{{}}").split("\n")
    commits = [line.split()[0] for line in lines if line]
    if not commits:
        sys.exit(f"{repo} has no tag {tag}")
    return commits[-1]  # of an annotated tag, the commit is the last


def commit_tag(repo, commit):
    """A tag of the commit, or None."""
    for line in git("ls-remote", "--tags", GITHUB + repo).splitlines():
        sha, ref = line.split()
        if sha == commit:
            return ref.removeprefix("refs/tags/").removesuffix("^{}")
    return None


def source_file(repo, tag, path):
    with urllib.request.urlopen(f"https://raw.githubusercontent.com/{repo}/{tag}/{path}", timeout=60) as response:
        return response.read().decode()


def listed_version(text, name, where):
    match = re.search(rf"^{re.escape(name)}=(\S+)$", text, re.MULTILINE)
    if not match:
        sys.exit(f"{where} has no {name}")
    return match[1]


def submodules(repo, commit):
    with tempfile.TemporaryDirectory() as directory:
        git("init", "-q", directory)
        git("-C", directory, "fetch", "-q", "--depth=1", "--filter=blob:none", GITHUB + repo, commit)
        tree = git("-C", directory, "ls-tree", "-r", "FETCH_HEAD")
    entries = (line.split(maxsplit=3) for line in tree.splitlines())
    return {path: sha for _, kind, sha, path in entries if kind == "commit"}


def query(body):
    request = urllib.request.Request(
        "https://api.osv.dev/v1/query", json.dumps(body).encode(), {"Content-Type": "application/json"}
    )
    with urllib.request.urlopen(request, timeout=60) as response:
        return json.load(response).get("vulns", [])


def cves(repo, tag, commit):
    """By commit and by tag: OSV finds some only one way, as fixes are often on another branch than the release."""
    known = query({"commit": commit})
    if tag:
        known += query({"version": tag, "package": {"ecosystem": "GIT", "name": GITHUB + repo}})
    return list({v["id"]: v for v in known}.values())


def main():
    path = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else DOCKERFILE
    dockerfile = path.read_text()
    found = []  # name and version to show, repository, tag or None, commit

    def add_commit(name, repo, commit):
        tag = commit_tag(repo, commit)
        found.append((name, tag or commit[:10], repo, tag, commit))

    def add_tag(name, version, repo, tag):
        found.append((name, version, repo, tag, tag_commit(repo, tag)))

    for repo, (pattern, tag_format) in LIBRARIES.items():
        versions = set(re.findall(pattern, dockerfile))
        if len(versions) != 1:
            sys.exit(f"{repo}: expected one version in {path}, found {sorted(versions)}")
        version = versions.pop()
        tag = tag_format.format(version)
        add_tag(repo, version, repo, tag)
        commit = found[-1][-1]
        if repo == "grpc/grpc":
            inside = submodules(repo, commit)
            for module, module_repo in GRPC_SUBMODULES.items():
                add_commit(f"{repo}: {module}", module_repo, inside[module])
        if repo == "aws/aws-sdk-cpp":
            crt = submodules(repo, commit)["crt/aws-crt-cpp"]
            add_commit(f"{repo}: aws-crt-cpp", "awslabs/aws-crt-cpp", crt)
            for module, sha in submodules("awslabs/aws-crt-cpp", crt).items():
                if module not in AWS_NOT_USED:
                    name = module.removeprefix("crt/")
                    add_commit(f"{repo}: {name}", "aws/s2n-tls" if name == "s2n" else f"awslabs/{name}", sha)
        if repo == "apache/arrow":
            where = "cpp/thirdparty/versions.txt"
            text = source_file(repo, tag, where)
            for name, (download, download_tag) in ARROW_DOWNLOADS.items():
                key = f"ARROW_{name}_BUILD_VERSION"
                replaced = set(re.findall(rf"{key}=(v?\d[\w.]*)", dockerfile))
                if len(replaced) > 1:
                    sys.exit(f"{key}: expected one version in {path}, found {sorted(replaced)}")
                version = replaced.pop() if replaced else listed_version(text, key, where)
                if re.fullmatch(r"[0-9a-f]{40}", version):
                    add_commit(f"{repo}: {download}", download, version)
                else:
                    add_tag(f"{repo}: {download}", version, download, download_tag.format(version))
        if repo == "open-telemetry/opentelemetry-cpp":
            where = "third_party_release"
            text = source_file(repo, tag, where)
            for name, download in OTEL_DOWNLOADS.items():
                version = listed_version(text, name, where)
                add_tag(f"{repo}: {download}", version, download, version)

    with concurrent.futures.ThreadPoolExecutor(8) as pool:
        results = list(pool.map(lambda library: cves(*library[2:]), found))
    bad = 0
    print("| Library | Version | Known CVEs |\n|---|---|---|")
    for (name, version, *_), known in zip(found, results):
        bad += len(known)
        text = "<br>".join(
            f"[{v['id']}](https://osv.dev/{v['id']}) {(v.get('summary') or '').replace('|', ' ')}".strip() for v in known
        )
        print(f"| {name} | {version} | {text or 'none'} |")
    print(f"\n{bad} known CVEs in the compiled libraries")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
