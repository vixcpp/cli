"""Signed local distribution upgrade with an actual CLI, SDK and managed plugin."""
import atexit
import hashlib
import http.server
import os
from pathlib import Path
import platform
import shutil
import ssl
import subprocess
import sys
import tarfile
import tempfile
import threading
import tomllib


cli = Path(sys.argv[1]).resolve()
runtime_tests = Path(sys.argv[2]).resolve()
release_tool = Path(sys.argv[3]).resolve()
sdk_build = Path(sys.argv[4]).resolve()
architecture = platform.machine().lower()
architecture = "aarch64" if architecture in ("aarch64", "arm64") else "x86_64"
if sys.platform == "darwin":
    host = architecture + "-macos"
elif sys.platform.startswith("linux"):
    host = architecture + "-linux-gnu"
else:
    raise RuntimeError("the signed POSIX distribution fixture supports Linux and macOS only")
signing_key = (
    "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60"
    "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a"
)
public_key = "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a"


def checked(command, **kwargs):
    result = subprocess.run(command, capture_output=True, timeout=180, **kwargs)
    if result.returncode:
        raise AssertionError(
            (command, result.returncode, result.stdout.decode(errors="replace"),
             result.stderr.decode(errors="replace"))
        )
    return result


with tempfile.TemporaryDirectory(prefix="vix signed distribution plugin upgrade ") as temp:
    base = Path(temp)
    sdk_prefix = base / "installed SDK"
    checked(["cmake", "--install", str(sdk_build), "--prefix", str(sdk_prefix)])
    assert (sdk_prefix / "include/vix/standard.hpp").is_file()
    assert (sdk_prefix / "lib/cmake/Vix/VixConfig.cmake").is_file()

    tls_dir = base / "local TLS authority"
    tls_dir.mkdir()
    cert = tls_dir / "server.pem"
    key = tls_dir / "server-key.pem"
    openssl_config = tls_dir / "openssl.cnf"
    openssl_config.write_text(
        "[req]\ndistinguished_name=subject\nx509_extensions=server\nprompt=no\n"
        "[subject]\nCN=127.0.0.1\n"
        "[server]\nsubjectAltName=IP:127.0.0.1\n"
        "basicConstraints=critical,CA:TRUE\n"
        "keyUsage=critical,digitalSignature,keyEncipherment,keyCertSign\n"
    )
    checked([
        "openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
        "-config", str(openssl_config),
        "-keyout", str(key), "-out", str(cert),
    ])

    served = {"manifest": b"", "signature": b"", "artifact": b""}

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            name = self.path.lstrip("/")
            body = served.get(name)
            if body is None:
                self.send_error(404)
                return
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Content-Type", "application/octet-stream")
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, *_args):
            pass

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(certfile=cert, keyfile=key)
    server.socket = context.wrap_socket(server.socket, server_side=True)
    atexit.register(server.server_close)
    atexit.register(server.shutdown)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    origin = f"https://127.0.0.1:{server.server_port}"

    trust = base / "fixture-trust.toml"
    trust.write_text(
        'format = 1\n\n[[trusted-key]]\nkey-id = "runtime-test"\n'
        'algorithm = "ed25519"\npublic-key = "' + public_key + '"\n'
    )
    release_env = dict(os.environ)
    release_env.update({
        "VIX_RELEASE_KEY_ID": "runtime-test",
        "VIX_RELEASE_SIGNING_KEY_HEX": signing_key,
        "VIX_RELEASE_TRUST_FILE": str(trust),
    })

    def make_archive(version):
        tree = base / ("distribution " + version)
        (tree / "bin").mkdir(parents=True)
        shutil.copy2(cli, tree / "bin/vix")
        (tree / "bin/vix").chmod((tree / "bin/vix").stat().st_mode | 0o111)
        shutil.copytree(sdk_prefix / "include", tree / "include")
        shutil.copytree(sdk_prefix / "lib", tree / "lib")
        (tree / "share/vix/distribution").mkdir(parents=True)
        (tree / "share/vix/trust").mkdir(parents=True)
        (tree / "share/vix/distribution/source.toml").write_text(
            'format = 1\n[channels.stable]\nmanifest = "' + origin + '/manifest"\n'
            'signature = "' + origin + '/signature"\n'
        )
        shutil.copy2(trust, tree / "share/vix/trust/releases.toml")
        archive = base / ("vix-" + version + ".tar.gz")
        with tarfile.open(archive, "w:gz", format=tarfile.USTAR_FORMAT) as output:
            for item in sorted(tree.rglob("*")):
                if item.is_symlink():
                    raise AssertionError("SDK distribution unexpectedly contains a symlink: " + str(item))
                relative = item.relative_to(tree)
                info = output.gettarinfo(str(item), arcname=relative.as_posix())
                info.uid = info.gid = 0
                info.uname = info.gname = ""
                if item.is_file():
                    with item.open("rb") as stream:
                        output.addfile(info, stream)
                else:
                    output.addfile(info)
        return archive

    def sign_archive(version, archive):
        signing_dir = base / ("signing " + version)
        signing_dir.mkdir()
        checked([
            str(release_tool), version, host, origin + "/artifact", str(archive),
        ], cwd=signing_dir, env=release_env)
        served["manifest"] = (signing_dir / "release-manifest.toml").read_bytes()
        served["signature"] = (signing_dir / "release-signature.toml").read_bytes()
        served["artifact"] = archive.read_bytes()
        parsed = tomllib.loads(served["manifest"].decode())
        assert parsed["version"] == version
        return hashlib.sha256(served["artifact"]).hexdigest()

    archive_one = make_archive("2.4.0")
    digest_one = sign_archive("2.4.0", archive_one)
    data = base / "isolated user data"
    home = base / "isolated home"
    cache = base / "isolated cache"
    config = base / "isolated config"
    state = base / "isolated state"
    for path in (data, home, cache, config, state):
        path.mkdir()
    env = dict(os.environ)
    env.update({
        "HOME": str(home), "XDG_DATA_HOME": str(data), "XDG_CACHE_HOME": str(cache),
        "XDG_CONFIG_HOME": str(config), "XDG_STATE_HOME": str(state),
        "SSL_CERT_FILE": str(cert), "NO_COLOR": "1", "VIX_REGISTRY_CONFIG": str(base / "no-registry"),
        "GIT_CONFIG_NOSYSTEM": "1", "GIT_AUTHOR_NAME": "Fixture", "GIT_COMMITTER_NAME": "Fixture",
        "GIT_AUTHOR_EMAIL": "fixture@example.invalid", "GIT_COMMITTER_EMAIL": "fixture@example.invalid",
    })
    (base / "no-registry").write_text("malformed registry config must not be consulted")
    install_root = data / "vix"
    exposed = base / "user bin" / "vix"
    exposed.parent.mkdir()
    checked([
        str(runtime_tests), "--real-distribution-bootstrap", origin,
        str(install_root), str(exposed), str(trust),
    ], env=env)
    assert (install_root / "install.toml").is_file()
    installed_cli = install_root / "current/bin/vix"
    assert hashlib.sha256(installed_cli.read_bytes()).digest() == hashlib.sha256(cli.read_bytes()).digest()

    def run(*args, expected=0, cwd=base):
        result = subprocess.run([str(exposed), *args], cwd=cwd, env=env,
                                capture_output=True, timeout=180)
        assert result.returncode == expected, (
            args, result.returncode, result.stdout.decode(errors="replace"),
            result.stderr.decode(errors="replace")
        )
        return result

    project = base / "workspace with spaces" / "consumer"
    project.parent.mkdir()
    run("new", str(project))
    run("build", cwd=project)
    app = run("run", "--diagnostics=off", cwd=project)
    assert b"Hello, world!" in app.stdout

    plugin_repo = base / "plugin source"
    (plugin_repo / "src").mkdir(parents=True)
    (plugin_repo / "vix.plugin.toml").write_text('format=1\nname="orbit"\ntarget="orbit_cli"\n')
    (plugin_repo / "vix.toml").write_text(
        'format=1\n[project]\nname="orbit"\n[[targets]]\nname="orbit_cli"\n'
        'kind="executable"\nsources=["src/main.cpp"]\n'
    )
    (plugin_repo / "src/main.cpp").write_text(
        '#include <iostream>\nint main(){std::cout << "orbit-fixture-ok\\n";}\n'
    )
    git_env = dict(env)
    checked(["git", "init", "-qb", "main", str(plugin_repo)], env=git_env)
    checked(["git", "-C", str(plugin_repo), "add", "."], env=git_env)
    checked(["git", "-C", str(plugin_repo), "commit", "-qm", "fixture"], env=git_env)
    source_revision = subprocess.check_output(
        ["git", "-C", str(plugin_repo), "rev-parse", "HEAD"], env=git_env, text=True
    ).strip()
    run("plugin", "install", plugin_repo.as_uri())
    assert run("orbit").stdout == b"orbit-fixture-ok\n"

    plugin_root = data / "vix/plugins"
    receipt_path = plugin_root / "records/orbit.toml"
    receipt_before = receipt_path.read_bytes()
    receipt_data = tomllib.loads(receipt_before.decode())
    assert receipt_data["commit"] == source_revision
    plugin_executable = plugin_root / "generations" / receipt_data["generation"] / "executable"
    plugin_digest_before = hashlib.sha256(plugin_executable.read_bytes()).hexdigest()
    plugin_mtime_before = plugin_executable.stat().st_mtime_ns
    first_sdk = install_root / "versions/2.4.0"
    cache_files = list((project / ".vix/build").rglob("CMakeCache.txt"))
    assert len(cache_files) == 1, cache_files
    assert str(first_sdk / "lib/cmake/Vix") in cache_files[0].read_text()

    archive_two = make_archive("2.5.0")
    digest_two = sign_archive("2.5.0", archive_two)
    update = run("upgrade")
    assert b"2.4.0" in update.stdout and b"2.5.0" in update.stdout, update.stdout
    assert (install_root / "current/bin/vix").resolve() == (install_root / "versions/2.5.0/bin/vix").resolve()
    run("build", cwd=project)
    upgraded_sdk = install_root / "versions/2.5.0"
    assert str(upgraded_sdk / "lib/cmake/Vix") in cache_files[0].read_text()
    assert b"Hello, world!" in run("run", "--diagnostics=off", cwd=project).stdout

    assert run("orbit").stdout == b"orbit-fixture-ok\n"
    assert receipt_path.read_bytes() == receipt_before
    assert hashlib.sha256(plugin_executable.read_bytes()).hexdigest() == plugin_digest_before
    assert plugin_executable.stat().st_mtime_ns == plugin_mtime_before
    assert tomllib.loads(receipt_path.read_text())["commit"] == source_revision
    already = run("upgrade")
    assert b"already up to date" in already.stdout
    assert digest_one != digest_two
    print("Signed distribution bootstrap/upgrade and real plugin preservation: PASS")
    server.shutdown()
    server.server_close()
