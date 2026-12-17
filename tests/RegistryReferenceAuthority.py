#!/usr/bin/env python3
"""Private, disposable protocol-v1 authority used only by the package E2E test.

This is deliberately a conformance fixture, not a deployable Registry service.
It uses HTTPS for publication and serves immutable metadata/object paths from
the same temporary filesystem tree.
"""

from __future__ import annotations

import argparse
import base64
import hashlib
import http.server
import json
import os
import pathlib
import re
import shutil
import ssl
import subprocess
import tempfile
import threading
import tomllib
import unittest
from urllib.parse import unquote


def sha256(data: bytes) -> str:
    return "sha256:" + hashlib.sha256(data).hexdigest()


def valid_name(value: str) -> bool:
    return (bool(value) and value[0] in "abcdefghijklmnopqrstuvwxyz0123456789" and
            value[-1] in "abcdefghijklmnopqrstuvwxyz0123456789" and
            all(("a" <= char <= "z") or ("0" <= char <= "9") or char == "-" for char in value) and
            "--" not in value)


def valid_identity(registry: str, publisher: str, package: str) -> bool:
    return all(valid_name(part) for part in registry.split(".")) and valid_name(publisher) and valid_name(package)


def field(name: str, value: str) -> bytes:
    return f"{len(name.encode())}:{name}{len(value.encode())}:{value}".encode()


def number(name: str, value: int) -> bytes:
    return field(name, str(value))


def parse_decimal(data: bytes, start: int, end: int) -> int:
    raw = data[start:end]
    if not raw or (len(raw) > 1 and raw.startswith(b"0")) or not raw.isdigit():
        raise ValueError("noncanonical decimal")
    return int(raw)


def parse_p10o(data: bytes) -> None:
    """Validate canonical P10O-v1 framing and path order, including raw bytes."""
    prefix = b"VIX-PACKAGE-CONTENT-v1\nentry-count="
    if not data.startswith(prefix):
        raise ValueError("invalid P10O header")
    offset = len(prefix)
    end = data.find(b"\n", offset)
    if end < 0:
        raise ValueError("truncated P10O count")
    count = parse_decimal(data, offset, end)
    offset = end + 1
    paths: list[bytes] = []
    for _ in range(count):
        if not data.startswith(b"entry\npath=", offset):
            raise ValueError("invalid P10O entry")
        offset += len(b"entry\npath=")
        colon = data.find(b":", offset)
        if colon < 0:
            raise ValueError("invalid P10O path length")
        length = parse_decimal(data, offset, colon)
        start = colon + 1
        path = data[start:start + length]
        offset = start + length
        if len(path) != length or data[offset:offset + 1] != b"\n":
            raise ValueError("truncated P10O path")
        path.decode("utf-8", "strict")
        if path.startswith(b"/") or any(part in (b"", b".", b"..") for part in path.split(b"/")):
            raise ValueError("unsafe P10O path")
        paths.append(path)
        offset += 1
        if data.startswith(b"type=4:file\n", offset):
            offset += len(b"type=4:file\n")
            if data.startswith(b"executable=1:0\n", offset):
                offset += len(b"executable=1:0\n")
            elif data.startswith(b"executable=1:1\n", offset):
                offset += len(b"executable=1:1\n")
            else:
                raise ValueError("invalid P10O executable field")
            if not data.startswith(b"content=", offset):
                raise ValueError("missing P10O content")
            offset += len(b"content=")
            colon = data.find(b":", offset)
            if colon < 0:
                raise ValueError("invalid P10O content length")
            size = parse_decimal(data, offset, colon)
            start = colon + 1
            offset = start + size
            if offset >= len(data) or data[offset:offset + 1] != b"\n":
                raise ValueError("truncated P10O file content")
            offset += 1
        elif data.startswith(b"type=7:symlink\n", offset):
            offset += len(b"type=7:symlink\n")
            if not data.startswith(b"target=", offset):
                raise ValueError("missing P10O link target")
            offset += len(b"target=")
            colon = data.find(b":", offset)
            if colon < 0:
                raise ValueError("invalid P10O target length")
            size = parse_decimal(data, offset, colon)
            start = colon + 1
            target = data[start:start + size]
            target_text = target.decode("utf-8", "strict")
            offset = start + size
            if offset >= len(data) or data[offset:offset + 1] != b"\n":
                raise ValueError("truncated P10O target")
            offset += 1
            if (not target_text or "\x00" in target_text or target_text.startswith(("/", "\\")) or
                    (len(target_text) >= 2 and target_text[1] == ":" and
                     (target_text[0].isalpha() and (len(target_text) == 2 or target_text[2] in "/\\")))):
                raise ValueError("unsafe P10O symlink target")
            resolved = path.decode("utf-8").split(b"/")[:-1]
            for segment in target.split(b"/"):
                if segment == b"..":
                    if not resolved:
                        raise ValueError("P10O symlink escapes package root")
                    resolved.pop()
                elif segment not in (b"", b"."):
                    resolved.append(segment)
        else:
            raise ValueError("unsupported P10O entry type")
    if offset != len(data) or paths != sorted(paths) or len(set(paths)) != len(paths):
        raise ValueError("noncanonical P10O ordering or trailing bytes")
    path_set = set(paths)
    for path in paths:
        segments = path.split(b"/")
        if any(b"\x00" in part for part in segments):
            raise ValueError("NUL in P10O path")
        for length in range(1, len(segments)):
            if b"/".join(segments[:length]) in path_set:
                raise ValueError("P10O leaf is an ancestor")


def version_semantics(version: str) -> bytes:
    match = re.fullmatch(r"(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(?:-(.+))?", version)
    if not match:
        raise ValueError("invalid canonical SemVer")
    return (number("major", int(match.group(1))) + number("minor", int(match.group(2))) +
            number("patch", int(match.group(3))) + field("prerelease", match.group(4) or ""))


def contract_semantics(text: str) -> bytes:
    doc = tomllib.loads(text)
    if set(doc) - {"format", "package", "packages", "integration", "exports"}:
        raise ValueError("unknown package contract fields")
    package = doc["package"]
    if set(package) != {"source", "registry", "publisher", "name", "version"}:
        raise ValueError("unsupported package identity fields")
    out = number("format", doc["format"])
    out += field("identity-source", "registry")
    out += field("registry", package["registry"])
    out += field("publisher", package["publisher"])
    out += field("package", package["name"])
    out += field("version", version_semantics(package["version"]).decode())
    dependencies = doc.get("packages", [])
    out += number("dependency-count", len(dependencies))
    for dep in dependencies:
        semantic = field("alias", dep["alias"])
        if dep["source"] == "registry":
            requirement = dep["requirement"]
            if len(requirement) != 1 or next(iter(requirement)) not in ("exact", "compatible"):
                raise ValueError("unsupported Registry requirement")
            kind, version = next(iter(requirement.items()))
            semantic += field("source", "registry") + field("registry", dep["registry"])
            semantic += field("publisher", dep["publisher"]) + field("package", dep["name"])
            semantic += field("version-kind", kind)
            semantic += field("version", version_semantics(version).decode())
        elif dep["source"] == "git":
            revision = dep["revision"]
            if len(revision) != 1 or next(iter(revision)) not in ("branch", "tag", "commit"):
                raise ValueError("unsupported Git requirement")
            kind, value = next(iter(revision.items()))
            semantic += field("source", "git") + field("repository", dep["repository"])
            semantic += field("repository-root", "true")
            semantic += field("revision-kind", kind) + field("revision", value)
        else:
            raise ValueError("unsupported package source")
        out += field("dependency", semantic.decode())
    integration = doc["integration"]
    if set(integration) != {"type", "include-roots"}:
        raise ValueError("unsupported integration fields")
    if integration["type"] == "native-vix":
        out += field("integration", "native-vix")
        roots = integration["include-roots"]
        out += number("include-root-count", len(roots))
        for root in roots:
            out += field("include-root", root)
    else:
        raise ValueError("reference fixture only implements native-vix metadata")
    exports = doc["exports"]
    if not isinstance(exports, list) or not exports:
        raise ValueError("package contract must declare exports")
    out += number("export-count", len(exports))
    for export in exports:
        if set(export) != {"name", "project-target"}:
            raise ValueError("unsupported export mapping")
        out += field("export-name", export["name"])
        out += field("export-target", export["project-target"])
    return out


def observation_digest(registry: str, publisher: str, package: str, sequence: int,
                       releases: list[dict[str, str]]) -> str:
    out = b"VIX-REGISTRY-OBSERVATION-CONTENT-v1\n" + number("format", 1)
    out += field("registry-id", registry) + number("sequence", sequence)
    out += field("publisher", publisher) + field("package-name", package)
    out += number("release-count", len(releases))
    for release in releases:
        parsed = tomllib.loads(release["contract"])
        identity = parsed["package"]
        out += field("release-registry", identity["registry"])
        out += field("release-publisher", identity["publisher"])
        out += field("release-package", identity["name"])
        out += field("version", version_semantics(release["version"]).decode())
        out += field("content-id", release["content_id"])
        out += field("contract", contract_semantics(release["contract"]).decode())
    return sha256(out)


def snapshot_digest(registry: str, sequence: int, entries: list[tuple[str, str, str]]) -> str:
    out = b"VIX-REGISTRY-SNAPSHOT-v1\n" + number("format", 1)
    out += field("registry-id", registry) + number("sequence", sequence)
    out += number("package-count", len(entries))
    for publisher, package, digest in entries:
        out += field("publisher", publisher) + field("package-name", package)
        out += field("observation-digest", digest)
    return sha256(out)


def quote_toml(value: str) -> str:
    return json.dumps(value, ensure_ascii=False)


class ReferenceAuthority:
    def __init__(self, root: pathlib.Path, registry: str, authority: str,
                 key_id: str, private_key: pathlib.Path, signer: pathlib.Path,
                 publisher_tokens: dict[str, str]):
        self.root = root
        self.registry = registry
        self.authority = authority
        self.key_id = key_id
        self.private_key = private_key
        self.signer = signer
        self.publisher_tokens = publisher_tokens
        self.releases: dict[tuple[str, str], list[dict[str, str]]] = {}
        self.sequence = 0
        self.lock = threading.Lock()
        self.fail_before_head_once = False

    def _write_immutable(self, relative: str, data: bytes) -> None:
        path = self.root / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        if path.exists():
            if path.read_bytes() != data:
                raise ValueError("immutable object collision")
            return
        temporary = path.with_suffix(path.suffix + ".pending")
        temporary.write_bytes(data)
        os.replace(temporary, path)

    def _publish_metadata(self, publisher: str, package: str) -> None:
        sequence = self.sequence + 1
        for releases in self.releases.values():
            for release in releases:
                content_id = release["content_id"]
                object_path = self.root / f"objects/sha256/{content_id[7:9]}/{content_id[9:]}"
                if not object_path.is_file() or sha256(object_path.read_bytes()) != content_id:
                    raise RuntimeError("candidate head would reference an unavailable or corrupt content object")
        all_packages = sorted(self.releases)
        observation_by_package = {
            identity: observation_digest(self.registry, identity[0], identity[1], sequence,
                                         sorted(self.releases[identity], key=lambda item: item["version"]))
            for identity in all_packages
        }
        entries = [(pub, name, observation_by_package[(pub, name)]) for pub, name in all_packages]
        snapshot = snapshot_digest(self.registry, sequence, entries)
        base = (f"metadata/v1/registries/{self.registry}/snapshots/{sequence}/sha256/"
                f"{snapshot[7:]}")
        manifest = (f'format = 1\nregistry-id = {quote_toml(self.registry)}\nsequence = {sequence}\npackages = [' +
            ", ".join("{ publisher = " + quote_toml(pub) + ", package-name = " + quote_toml(name) +
                       ", observation-digest = " + quote_toml(digest) + " }" for pub, name, digest in entries) + "]\n").encode()
        self._write_immutable(base + "/snapshot.toml", manifest)
        for (pub, name), releases in self.releases.items():
            content = (f'format = 1\nregistry-id = {quote_toml(self.registry)}\nsequence = {sequence}\n'
                       f'snapshot-digest = {quote_toml(snapshot)}\npublisher = {quote_toml(pub)}\n'
                       f'package-name = {quote_toml(name)}\n')
            for release in sorted(releases, key=lambda item: item["version"]):
                content += ("\n[[releases]]\n" + f'version = {quote_toml(release["version"])}\n'
                            f'content-id = {quote_toml(release["content_id"])}\n'
                            f'contract = {quote_toml(release["contract"])}\n')
            self._write_immutable(base + f"/publishers/{pub}/packages/{name}.toml", content.encode())
        if self.fail_before_head_once:
            self.fail_before_head_once = False
            raise RuntimeError("injected failure before head commit")
        payload = (b"VIX-REGISTRY-HEAD-v1\n" + number("format", 1) +
                   field("registry-id", self.registry) + number("sequence", sequence) +
                   field("snapshot-digest", snapshot) + field("authority-id", self.authority) +
                   field("key-id", self.key_id))
        with tempfile.TemporaryDirectory(prefix="vix-reference-sign-") as directory:
            message_path = pathlib.Path(directory) / "message"
            signature_path = pathlib.Path(directory) / "signature"
            message_path.write_bytes(payload)
            subprocess.run([str(self.signer), "--sign", str(self.private_key), str(message_path),
                            str(signature_path)], check=True, stdout=subprocess.DEVNULL,
                           stderr=subprocess.PIPE)
            sig = signature_path.read_bytes().hex()
        head = (f'format = 1\nregistry-id = {quote_toml(self.registry)}\nsequence = {sequence}\n'
                f'snapshot-digest = {quote_toml(snapshot)}\nauthority-id = {quote_toml(self.authority)}\n'
                f'key-id = {quote_toml(self.key_id)}\nsignature = {quote_toml(sig)}\n').encode()
        target = self.root / f"metadata/v1/registries/{self.registry}/head.toml"
        target.parent.mkdir(parents=True, exist_ok=True)
        temporary = target.with_suffix(".toml.pending")
        temporary.write_bytes(head)
        os.replace(temporary, target)

    def submit(self, token: str, body: dict) -> tuple[int, dict]:
        required = {"protocol", "registry", "publisher", "package", "version", "contract_toml", "content_id", "content_p10o_base64"}
        if set(body) != required or body.get("protocol") != "vix-package-publication-v1":
            return 400, {"status": "invalid_package"}
        registry, publisher, package = body["registry"], body["publisher"], body["package"]
        if registry != self.registry:
            return 400, {"status": "invalid_package"}
        if self.publisher_tokens.get(publisher) != token:
            return 401, {"status": "unauthorized"}
        try:
            contract_text = body["contract_toml"]
            contract = tomllib.loads(contract_text)
            if set(contract) - {"format", "package", "packages", "integration", "exports"} or contract.get("format") != 1:
                return 422, {"status": "invalid_package"}
            package_table = contract["package"]
            if (set(package_table) != {"source", "registry", "publisher", "name", "version"} or
                    package_table["source"] != "registry" or
                    not valid_identity(package_table["registry"], package_table["publisher"], package_table["name"]) or
                    not contract.get("exports")):
                return 422, {"status": "invalid_package"}
            if (package_table["registry"], package_table["publisher"], package_table["name"], package_table["version"]) != (
                    registry, publisher, package, body["version"]):
                return 422, {"status": "invalid_package"}
            contract_semantics(contract_text)
            content = base64.b64decode(body["content_p10o_base64"], validate=True)
            parse_p10o(content)
            if sha256(content) != body["content_id"]:
                # The current publisher parses application statuses only on
                # 2xx replies; preserve its defined error identity.
                return 200, {"status": "content_mismatch"}
        except (ValueError, KeyError, TypeError, tomllib.TOMLDecodeError):
            return 422, {"status": "invalid_package"}

        key = (publisher, package)
        with self.lock:
            old = next((item for item in self.releases.get(key, []) if item["version"] == body["version"]), None)
            if old:
                if old["content_id"] != body["content_id"]:
                    return 409, {"status": "version_conflict"}
                object_path = self.root / f"objects/sha256/{old['content_id'][7:9]}/{old['content_id'][9:]}"
                if object_path.is_file() and sha256(object_path.read_bytes()) == old["content_id"]:
                    return 200, {"status": "already_exists_same_content"}
                if object_path.exists():
                    return 500, {"status": "registry_error"}
                self._write_immutable(object_path.relative_to(self.root).as_posix(), content)
                return 200, {"status": "already_exists_same_content"}
            object_path = f"objects/sha256/{body['content_id'][7:9]}/{body['content_id'][9:]}"
            self._write_immutable(object_path, content)
            self.releases.setdefault(key, []).append({"version": body["version"], "content_id": body["content_id"],
                                                       "contract": contract_text})
            try:
                self._publish_metadata(publisher, package)
            except Exception:
                self.releases[key].pop()
                if not self.releases[key]:
                    del self.releases[key]
                return 500, {"status": "registry_error"}
            self.sequence += 1
        return 201, {"status": "accepted"}


class Handler(http.server.BaseHTTPRequestHandler):
    authority: ReferenceAuthority
    root: pathlib.Path
    request_log: list[str]

    def log_message(self, *_args) -> None:
        return

    def do_POST(self) -> None:
        self.request_log.append("POST " + self.path)
        if self.path == "/api/v1/authorizations":
            self._json(201, {"authorization_url": "https://localhost/authorize",
                             "code": "ABCDEF12345", "poll_token": "vixpoll_" + "a" * 64})
            return
        if self.path == "/api/v1/authorizations/poll":
            self._json(200, {"status": "denied"})
            return
        if self.path != "/packages":
            self.send_error(404)
            return
        if self.headers.get("Authorization") != "Bearer publisher-token":
            self._json(401, {"status": "unauthorized"})
            return
        try:
            length = int(self.headers.get("Content-Length", "-1"))
            if length < 0 or length > 64 * 1024 * 1024:
                self._json(413, {"status": "invalid_package"})
                return
            body = json.loads(self.rfile.read(length))
            status, response = self.authority.submit("publisher-token", body)
            self._json(status, response)
        except Exception:
            self._json(400, {"status": "invalid_package"})

    def _json(self, status: int, value: dict) -> None:
        data = json.dumps(value, separators=(",", ":")).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self) -> None:
        self.request_log.append("GET " + self.path)
        relative = unquote(self.path.split("?", 1)[0]).lstrip("/")
        candidate = (self.root / relative).resolve()
        if not candidate.is_relative_to(self.root.resolve()) or not candidate.is_file():
            self.send_error(404)
            return
        data = candidate.read_bytes()
        self.send_response(200)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def run_reference_e2e(cli: pathlib.Path, signer: pathlib.Path, system_ca: bool = False,
                      bundled_lib_dir: pathlib.Path | None = None,
                      expect_trust_failure: bool = False) -> None:
    """Run two actual CLI publish/add/install/build/run flows (vix and corp)."""
    with tempfile.TemporaryDirectory(prefix="vix-reg-p1-") as directory:
        base = pathlib.Path(directory)
        cert = base / "server.pem"
        key = base / "server.key"
        subprocess.run([OPENSSL_EXECUTABLE, "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", str(key),
                        "-out", str(cert), "-subj", "/CN=localhost", "-addext", "subjectAltName=DNS:localhost",
                        "-days", "1"], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        other_cert = base / "untrusted.pem"
        subprocess.run([OPENSSL_EXECUTABLE, "req", "-x509", "-newkey", "rsa:2048", "-nodes",
                        "-keyout", str(base / "untrusted.key"), "-out", str(other_cert),
                        "-subj", "/CN=untrusted.local", "-days", "1"], check=True,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        if system_ca and not expect_trust_failure:
            # This mode runs only in a disposable root-owned Ubuntu container.
            # It exercises the OS trust store without any certificate override.
            trust_file = pathlib.Path("/usr/local/share/ca-certificates/vix-cli-reference.crt")
            shutil.copyfile(cert, trust_file)
            subprocess.run(["update-ca-certificates"], check=True, stdout=subprocess.DEVNULL)
        for registry in ("vix", "corp"):
            case = base / registry
            case.mkdir()
            signing_key = case / "authority.pem"
            public_key = case / "authority.pub"
            subprocess.run([str(signer), "--generate", str(signing_key), str(public_key)], check=True)
            public_hex = public_key.read_bytes().hex()
            authority = ReferenceAuthority(case / "site", registry, registry + "-authority", "test-key",
                                           signing_key, signer, {"acme": "publisher-token"})
            Handler.authority = authority
            Handler.root = authority.root
            Handler.request_log = []
            server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
            tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            tls.load_cert_chain(certfile=str(cert), keyfile=str(key))
            server.socket = tls.wrap_socket(server.socket, server_side=True)
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            endpoint = f"https://localhost:{server.server_port}"
            publisher = case / "publisher"
            (publisher / "include").mkdir(parents=True)
            (publisher / "src").mkdir()
            (publisher / "vix.package.toml").write_text(
                f'format = 1\n[package]\nsource = "registry"\nregistry = "{registry}"\npublisher = "acme"\n'
                'name = "answer"\nversion = "1.0.0"\n[integration]\ntype = "native-vix"\n'
                'include-roots = ["include"]\n[[exports]]\nname = "core"\nproject-target = "answer_core"\n')
            (publisher / "include/answer.hpp").write_text("#pragma once\nint answer();\n")
            (publisher / "src/answer.cpp").write_text('#include "answer.hpp"\nint answer() { return 42; }\n')
            (publisher / "vix.toml").write_text(
                'format = 1\n[project]\nname = "answer"\n[[targets]]\nname = "answer_core"\nkind = "static"\n'
                'sources = ["src/answer.cpp"]\n[targets.includes]\npublic = ["include"]\n')
            config = case / "publishing.toml"
            config.write_text(f'format = 1\n[registries.{registry}]\nendpoint = "{endpoint}"\ntoken_env = "VIX_TEST_TOKEN"\n')
            env = os.environ.copy()
            for proxy_variable in ("HTTP_PROXY", "HTTPS_PROXY", "ALL_PROXY", "http_proxy", "https_proxy", "all_proxy"):
                env.pop(proxy_variable, None)
            env.update({"HOME": str(case / "home"), "XDG_CONFIG_HOME": str(case / "config"),
                        "XDG_CACHE_HOME": str(case / "cache"), "XDG_STATE_HOME": str(case / "state"),
                        "VIX_PUBLISH_CONFIG": str(config), "VIX_TEST_TOKEN": "publisher-token"})
            env.pop("SSL_CERT_FILE", None)
            env.pop("SSL_CERT_DIR", None)
            if not system_ca:
                env["SSL_CERT_FILE"] = str(cert)
            if bundled_lib_dir:
                env["LD_LIBRARY_PATH"] = str(bundled_lib_dir)
            pathlib.Path(env["HOME"]).mkdir()
            wrong_host_config = case / "wrong-host-publishing.toml"
            wrong_host_config.write_text(
                f'format = 1\n[registries.{registry}]\nendpoint = "https://127.0.0.1:{server.server_port}"\n'
                'token_env = "VIX_TEST_TOKEN"\n')
            wrong_host_env = {**env, "VIX_PUBLISH_CONFIG": str(wrong_host_config)}
            wrong_host = subprocess.run([str(cli), "publish"], cwd=publisher, env=wrong_host_env,
                                        text=True, capture_output=True, timeout=40)
            assert wrong_host.returncode != 0 and not Handler.request_log
            if not system_ca:
                untrusted_env = {**env, "SSL_CERT_FILE": str(other_cert)}
                untrusted = subprocess.run([str(cli), "publish"], cwd=publisher, env=untrusted_env,
                                           text=True, capture_output=True, timeout=40)
                assert untrusted.returncode != 0 and not Handler.request_log
            if expect_trust_failure:
                missing_ca = subprocess.run([str(cli), "publish"], cwd=publisher, env=env,
                                            text=True, capture_output=True, timeout=40)
                assert missing_ca.returncode != 0 and not Handler.request_log
                server.shutdown()
                return
            if registry == "vix":
                browser_config = case / "browser-publishing.toml"
                browser_config.write_text(
                    f'format = 1\n[registries.vix]\nendpoint = "{endpoint}"\n')
                browser_env = env.copy()
                browser_env.pop("VIX_TEST_TOKEN", None)
                browser_env.pop("VIX_REGISTRY_TOKEN", None)
                browser_env.pop("CI", None)
                browser_env["VIX_PUBLISH_CONFIG"] = str(browser_config)
                browser = subprocess.run([str(cli), "publish"], cwd=publisher, env=browser_env,
                                         text=True, capture_output=True, timeout=40)
                assert browser.returncode != 0 and "Authorization required" in browser.stdout, (
                    browser.returncode, browser.stdout, browser.stderr)
                assert "POST /api/v1/authorizations" in Handler.request_log
                assert "POST /api/v1/authorizations/poll" in Handler.request_log
                assert not authority.releases.get(("acme", "answer"))
                if not system_ca:
                    ca_dir = case / "ca-dir"
                    ca_dir.mkdir()
                    shutil.copyfile(cert, ca_dir / "reference.pem")
                    subprocess.run([OPENSSL_EXECUTABLE, "rehash", str(ca_dir)], check=True,
                                   stdout=subprocess.DEVNULL)
                    directory_env = browser_env.copy()
                    directory_env.pop("SSL_CERT_FILE", None)
                    directory_env["SSL_CERT_DIR"] = str(ca_dir)
                    directory_browser = subprocess.run([str(cli), "publish"], cwd=publisher,
                                                       env=directory_env, text=True,
                                                       capture_output=True, timeout=40)
                    assert directory_browser.returncode != 0
                    assert "Authorization required" in directory_browser.stdout
            result = subprocess.run([str(cli), "publish"], cwd=publisher, env=env, text=True,
                                    capture_output=True, timeout=40)
            if result.returncode != 0:
                raise AssertionError("vix publish failed: " + result.stdout + result.stderr)
            assert result.stdout == "Published acme/answer@1.0.0\n"
            assert len(authority.releases[("acme", "answer")]) == 1
            release = authority.releases[("acme", "answer")][0]
            object_path = authority.root / f"objects/sha256/{release['content_id'][7:9]}/{release['content_id'][9:]}"
            assert object_path.is_file()
            metadata_root = authority.root / f"metadata/v1/registries/{registry}"
            assert (metadata_root / "head.toml").is_file()
            assert list(metadata_root.glob("snapshots/*/sha256/*/snapshot.toml"))
            assert list(metadata_root.glob("snapshots/*/sha256/*/publishers/acme/packages/answer.toml"))
            # Identical publication is idempotent; unauthorized publication and
            # changed bytes for an immutable version fail through the real CLI.
            retry = subprocess.run([str(cli), "publish"], cwd=publisher, env=env, text=True,
                                   capture_output=True, timeout=40)
            assert retry.returncode == 0
            assert retry.stdout == "Up to date acme/answer@1.0.0\n"
            verbose_retry = subprocess.run([str(cli), "--verbose", "publish"], cwd=publisher,
                                           env=env, text=True, capture_output=True, timeout=40)
            assert verbose_retry.returncode == 0
            assert release["content_id"] in verbose_retry.stdout
            quiet_retry = subprocess.run([str(cli), "--quiet", "publish"], cwd=publisher,
                                         env=env, text=True, capture_output=True, timeout=40)
            assert quiet_retry.returncode == 0 and quiet_retry.stdout == ""
            env["VIX_TEST_TOKEN"] = "wrong-token"
            unauthorized = subprocess.run([str(cli), "publish"], cwd=publisher, env=env, text=True,
                                           capture_output=True, timeout=40)
            assert unauthorized.returncode != 0 and len(authority.releases[("acme", "answer")]) == 1
            env["VIX_TEST_TOKEN"] = "publisher-token"
            source_path = publisher / "src/answer.cpp"
            original_source = source_path.read_bytes()
            source_path.write_text('#include "answer.hpp"\nint answer() { return 43; }\n')
            conflict = subprocess.run([str(cli), "publish"], cwd=publisher, env=env, text=True,
                                      capture_output=True, timeout=40)
            assert conflict.returncode != 0 and len(authority.releases[("acme", "answer")]) == 1
            source_path.write_bytes(original_source)

            consumer = case / "consumer"
            consumer.mkdir()
            (consumer / "vix.toml").write_text(
                f'format = 1\n[project]\nname = "consumer"\n[[targets]]\nname = "app"\nkind = "executable"\n'
                'sources = ["main.cpp"]\n')
            (consumer / "main.cpp").write_text('#include <answer.hpp>\nint main() { return answer() == 42 ? 0 : 1; }\n')
            registries = case / "registries.toml"
            def write_registry_config(trusted_public: str) -> None:
                registries.write_text(
                    f'format = 1\n[[registry]]\nid = "{registry}"\nauthority-id = "{registry}-authority"\n'
                    f'locations = ["{endpoint}"]\n[[trusted-key]]\nauthority-id = "{registry}-authority"\n'
                    f'key-id = "test-key"\nalgorithm = "ed25519"\npublic-key = "{trusted_public}"\n')
            write_registry_config("00" * 32)
            env["VIX_REGISTRY_CONFIG"] = str(registries)
            add_args = [str(cli), "add", "acme/answer", "--registry", registry,
                        "--version", "exact=1.0.0"]
            wrong_authority = subprocess.run(add_args, cwd=consumer, env=env, text=True,
                                             capture_output=True, timeout=40)
            assert wrong_authority.returncode != 0
            write_registry_config(public_hex)
            head_path = authority.root / f"metadata/v1/registries/{registry}/head.toml"
            valid_head = head_path.read_bytes()
            corrupted_head = valid_head.replace(b"signature = \"", b"signature = \"00", 1)
            head_path.write_bytes(corrupted_head)
            bad_signature = subprocess.run(add_args, cwd=consumer, env=env, text=True,
                                           capture_output=True, timeout=40)
            assert bad_signature.returncode != 0
            head_path.write_bytes(valid_head)
            head_path.unlink()
            missing_head = subprocess.run(add_args, cwd=consumer, env=env, text=True,
                                          capture_output=True, timeout=40)
            assert missing_head.returncode != 0
            head_path.write_bytes(valid_head)
            for extra in ([], ["--version", "exact=1.0.0"]):
                missing_package = subprocess.run(
                    [str(cli), "add", "acme/nonexistent", "--registry", registry, *extra],
                    cwd=consumer, env=env, text=True, capture_output=True, timeout=40)
                assert missing_package.returncode != 0
                assert "package not found" in missing_package.stderr, missing_package.stderr
                assert "package: acme/nonexistent" in missing_package.stderr
                assert f"registry: {registry}" in missing_package.stderr
                assert "supply an explicit --version" not in missing_package.stderr
            valid_registry_config = registries.read_text()
            registries.write_text(valid_registry_config.replace(endpoint, "https://localhost:1"))
            for extra in ([], ["--version", "exact=1.0.0"]):
                unavailable = subprocess.run(
                    [str(cli), "add", "acme/answer", "--registry", registry, *extra],
                    cwd=consumer, env=env, text=True, capture_output=True, timeout=40)
                assert unavailable.returncode != 0
                assert "connection refused" in unavailable.stderr.lower(), unavailable.stderr
                assert "package: acme/answer" in unavailable.stderr
                assert f"registry: {registry}" in unavailable.stderr
                assert "endpoint: https://localhost:1" in unavailable.stderr
            registries.write_text(valid_registry_config)
            result = subprocess.run(add_args, cwd=consumer, env=env, text=True,
                                    capture_output=True, timeout=60)
            if result.returncode != 0:
                raise AssertionError("vix add failed: " + result.stdout + result.stderr)
            lockfile = (consumer / "vix.lock").read_text()
            assert f'registry = "{registry}"' in lockfile and release["content_id"] in lockfile
            manifest_before_repeat = (consumer / "vix.toml").read_bytes()
            lock_before_repeat = (consumer / "vix.lock").read_bytes()
            repeated_add = subprocess.run(add_args, cwd=consumer, env=env, text=True,
                                          capture_output=True, timeout=40)
            assert repeated_add.returncode == 0
            assert repeated_add.stdout.startswith("Already added acme/answer@1.0.0")
            assert (consumer / "vix.toml").read_bytes() == manifest_before_repeat
            assert (consumer / "vix.lock").read_bytes() == lock_before_repeat
            saved_object = object_path.read_bytes()
            object_path.unlink()
            missing_object = subprocess.run([str(cli), "install"], cwd=consumer, env=env, text=True,
                                            capture_output=True, timeout=40)
            assert missing_object.returncode != 0
            object_path.write_bytes(saved_object)
            object_path.write_bytes(saved_object[:-1] + bytes([saved_object[-1] ^ 1]))
            corrupted_object = subprocess.run([str(cli), "install"], cwd=consumer, env=env, text=True,
                                              capture_output=True, timeout=40)
            assert corrupted_object.returncode != 0
            object_path.write_bytes(saved_object)
            install = subprocess.run([str(cli), "install"], cwd=consumer, env=env, text=True,
                                     capture_output=True, timeout=60)
            if install.returncode != 0:
                raise AssertionError("vix install failed: " + install.stdout + install.stderr)
            manifest = (consumer / "vix.toml").read_text()
            assert "[[targets.package-uses]]" in manifest and "package = 'answer'" in manifest
            assert "target = 'core'" in manifest and manifest.endswith("\n")
            build = subprocess.run([str(cli), "build", "app"], cwd=consumer, env=env, text=True,
                                   capture_output=True, timeout=60)
            if build.returncode != 0:
                raise AssertionError("vix build failed: " + build.stdout + build.stderr)
            executable = consumer / "build" / "app"
            if not executable.exists():
                candidates = [path for path in consumer.rglob("app") if path.is_file()]
                if not candidates:
                    visible = [path.relative_to(consumer).as_posix() for path in consumer.rglob("*")
                               if path.is_file() and ".vix/packages" not in path.as_posix()]
                    raise AssertionError("vix build did not produce app executable; files=" + repr(visible) +
                                         " stdout=" + build.stdout + " stderr=" + build.stderr)
                executable = candidates[0]
            subprocess.run([str(executable)], check=True, timeout=10)
            assert any(item.startswith("POST /packages") for item in Handler.request_log)
            assert any(item.startswith("GET /metadata/v1/registries/" + registry + "/head.toml")
                       for item in Handler.request_log)
            assert any(item == "GET /objects/sha256/" + release["content_id"][7:9] + "/" +
                       release["content_id"][9:] for item in Handler.request_log)
            server.shutdown()
            server.server_close()
            thread.join(timeout=5)


class AuthorityUnitTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory(prefix="vix-reference-unit-")
        self.root = pathlib.Path(self.temporary.name)
        self.key = self.root / "authority.pem"
        self.public_key = self.root / "authority.pub"
        self.signer = REFERENCE_SIGNER
        subprocess.run([str(self.signer), "--generate", str(self.key), str(self.public_key)], check=True)
        self.authority = ReferenceAuthority(self.root / "site", "corp", "corp-root", "test-key",
                                            self.key, self.signer, {"acme": "token"})

    def tearDown(self) -> None:
        self.temporary.cleanup()

    @staticmethod
    def body(content: bytes = b"VIX-PACKAGE-CONTENT-v1\nentry-count=0\n") -> dict:
        contract = ('format = 1\n[package]\nsource = "registry"\nregistry = "corp"\n'
                    'publisher = "acme"\nname = "widget"\nversion = "1.0.0"\n'
                    '[integration]\ntype = "native-vix"\ninclude-roots = []\n'
                    '[[exports]]\nname = "core"\nproject-target = "core"\n')
        return {"protocol": "vix-package-publication-v1", "registry": "corp", "publisher": "acme",
                "package": "widget", "version": "1.0.0", "contract_toml": contract,
                "content_id": sha256(content), "content_p10o_base64": base64.b64encode(content).decode()}

    def test_p10o_vectors(self) -> None:
        empty = b"VIX-PACKAGE-CONTENT-v1\nentry-count=0\n"
        parse_p10o(empty)
        self.assertEqual(sha256(empty), "sha256:9b059bd13a4a359dbbe59af8a5f21e7cbad75537d026f3d596552340ff15ee6e")
        with self.assertRaises(ValueError):
            parse_p10o(b"VIX-PACKAGE-CONTENT-v1\nentry-count=00\n")

    def test_observation_semantics_vector(self) -> None:
        contract = ('format = 1\n[package]\nsource = "registry"\nregistry = "vix"\n'
                    'publisher = "demo"\nname = "widget"\nversion = "1.2.3"\n'
                    '[integration]\ntype = "native-vix"\ninclude-roots = ["include"]\n'
                    '[[exports]]\nname = "core"\nproject-target = "core"\n')
        digest = observation_digest("vix", "demo", "widget", 1, [{
            "version": "1.2.3", "content_id": "sha256:" + "b" * 64, "contract": contract}])
        self.assertEqual(digest, "sha256:37067150a2e6f21d139c43680d47aa94d61ae28ceb8713a1f11d1a830bdb012f")

    def test_idempotence_conflict_auth_digest_and_unknown_registry(self) -> None:
        body = self.body()
        self.assertEqual(self.authority.submit("bad", body)[0], 401)
        self.assertEqual(self.authority.submit("token", dict(body, registry="missing"))[0], 400)
        self.assertEqual(self.authority.submit("token", dict(body, content_id="sha256:" + "0" * 64))[1]["status"],
                         "content_mismatch")
        self.assertEqual(self.authority.submit("token", body)[1]["status"], "accepted")
        self.assertEqual(self.authority.submit("token", body)[1]["status"], "already_exists_same_content")
        object_path = self.authority.root / "objects/sha256" / body["content_id"][7:9] / body["content_id"][9:]
        object_path.unlink()
        self.assertEqual(self.authority.submit("token", body)[1]["status"], "already_exists_same_content")
        self.assertEqual(sha256(object_path.read_bytes()), body["content_id"])
        object_path.write_bytes(b"corrupt")
        self.assertEqual(self.authority.submit("token", body)[1]["status"], "registry_error")
        object_path.write_bytes(base64.b64decode(body["content_p10o_base64"]))
        self.assertEqual(self.authority.submit("token", self.body(
            b"VIX-PACKAGE-CONTENT-v1\nentry-count=1\nentry\npath=1:x\ntype=4:file\n"
            b"executable=1:0\ncontent=1:y\n"))[1]["status"], "version_conflict")

    def test_failed_pre_head_commit_never_exposes_head_and_retries(self) -> None:
        self.authority.fail_before_head_once = True
        body = self.body()
        self.assertEqual(self.authority.submit("token", body)[1]["status"], "registry_error")
        head = self.authority.root / "metadata/v1/registries/corp/head.toml"
        self.assertFalse(head.exists())
        self.assertEqual(self.authority.sequence, 0)
        self.assertEqual(self.authority.submit("token", body)[1]["status"], "accepted")
        self.assertTrue(head.is_file())
        self.assertEqual(self.authority.sequence, 1)

    def test_competing_version_submissions_have_one_winner(self) -> None:
        from concurrent.futures import ThreadPoolExecutor
        first = self.body()
        second = self.body(b"VIX-PACKAGE-CONTENT-v1\nentry-count=1\nentry\npath=1:x\ntype=4:file\n"
                           b"executable=1:0\ncontent=1:y\n")
        with ThreadPoolExecutor(max_workers=2) as pool:
            results = list(pool.map(lambda value: self.authority.submit("token", value), (first, second)))
        statuses = sorted(result[1]["status"] for result in results)
        self.assertEqual(statuses, ["accepted", "version_conflict"])
        self.assertEqual(self.authority.sequence, 1)


REFERENCE_SIGNER = pathlib.Path()
OPENSSL_EXECUTABLE = "openssl"


def main() -> None:
    if not __debug__:
        raise SystemExit("reference tests require Python assertions; do not use -O/PYTHONOPTIMIZE")
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", type=pathlib.Path)
    parser.add_argument("--signer", type=pathlib.Path)
    parser.add_argument("--openssl", default="openssl")
    parser.add_argument("--unit-only", action="store_true")
    parser.add_argument("--system-ca", action="store_true",
                        help="use a disposable container's system CA store instead of SSL_CERT_FILE")
    parser.add_argument("--missing-ca", action="store_true",
                        help="verify that a disposable container without a CA store fails closed")
    parser.add_argument("--bundled-lib-dir", type=pathlib.Path)
    args = parser.parse_args()
    if args.unit_only:
        if not args.signer or not args.signer.is_file():
            raise SystemExit("--unit-only also requires --signer")
        global REFERENCE_SIGNER
        REFERENCE_SIGNER = args.signer.resolve()
        unittest.main(argv=[__file__])
        return
    if not args.cli or not args.cli.is_file():
        raise SystemExit("--cli must name the built vix executable")
    if not args.signer or not args.signer.is_file():
        raise SystemExit("--signer must name the test-only Ed25519 helper")
    if args.system_ca and args.missing_ca:
        raise SystemExit("select only one system CA fixture mode")
    if args.system_ca or args.missing_ca:
        if os.environ.get("VIX_TEST_ISOLATED_CA_CONTAINER") != "1" or os.geteuid() != 0:
            raise SystemExit("--system-ca requires a disposable root-owned test container")
        if not args.bundled_lib_dir:
            raise SystemExit("system CA fixture mode requires --bundled-lib-dir")
        loaded = subprocess.run(["ldd", str(args.cli)], check=True, text=True, capture_output=True,
                                env={**os.environ, "LD_LIBRARY_PATH": str(args.bundled_lib_dir)}).stdout
        if str(args.bundled_lib_dir / "libcrypto.so.3") not in loaded:
            raise SystemExit("test CLI did not load the bundled OpenSSL library")
    global OPENSSL_EXECUTABLE
    OPENSSL_EXECUTABLE = args.openssl
    run_reference_e2e(args.cli.resolve(), args.signer.resolve(), args.system_ca or args.missing_ca,
                      args.bundled_lib_dir, args.missing_ca)


if __name__ == "__main__":
    main()
