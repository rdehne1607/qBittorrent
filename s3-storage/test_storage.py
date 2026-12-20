"""Integration checks with a disposable local S3-compatible endpoint."""
import json
import os
from pathlib import Path
import socket
import runpy
import http.client
import subprocess
import sys
import tempfile
import time

launcher = Path(__file__).with_name("media-s3")
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    bucket = root / "buckets" / "media-test"
    bucket.mkdir(parents=True)
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    addr = "127.0.0.1:" + str(port)
    creds = dict(os.environ, AWS_ACCESS_KEY_ID="local-test", AWS_SECRET_ACCESS_KEY="testsecret",
                 AWS_EC2_METADATA_DISABLED="true")
    creds.pop("AWS_SESSION_TOKEN", None)
    proc = subprocess.Popen(["rclone", "serve", "s3", str(bucket.parent), "--config=/dev/null",
                             "--addr", addr, "--auth-key", "local-test,testsecret"])
    try:
        for attempt in range(80):
            try:
                with socket.create_connection(("127.0.0.1", port), timeout=0.2):
                    break
            except OSError:
                time.sleep(0.1)
        config = root / "test.json"
        mount = root / "mount"
        row = {"uri": "s3://media-test/library", "endpoint": "http://" + addr,
               "cache": str(root / "cache"), "mount": str(mount)}
        config.write_text(json.dumps([row]))

        def run(*args, failure=False):
            result = subprocess.run([sys.executable, str(launcher), str(config), *args], env=creds,
                                    capture_output=True, timeout=100)
            assert bool(result.returncode) == failure, (args, result.stdout, result.stderr)
            return result

        run("check", failure=True)
        run("init")
        run("check")
        source = root / "input"
        source.mkdir()
        data = os.urandom(100000)
        (source / "sample.bin").write_bytes(data)
        run("import", str(source))
        assert (bucket / "library/sample.bin").read_bytes() == data
        (source / "sample.bin").write_bytes(b"conflict")
        run("import", str(source), failure=True)
        assert (bucket / "library/sample.bin").read_bytes() == data
        for invalid in ({"uri": "s3://media-test/../escape"}, {"mount": str(root / "cache/sub")},
                        {"endpoint": "http://storage.example"}, {"readOnly": "false"}, {"typo": 1}):
            config.write_text(json.dumps([row | invalid]))
            run("check", failure=True)
        config.write_text(json.dumps([row | {"readOnly": True}]))
        run("check")
        run("import", str(source), failure=True)
        print("Authenticated S3 initialization, read, immutable copy, collision and validation passed", flush=True)
        config.write_text(json.dumps([row]))
        if os.getenv("TEST_FUSE") == "1":
            run("run", sys.executable, "-c", "import pathlib,sys; p=pathlib.Path(sys.argv[1]); "
                "assert (p/'sample.bin').stat().st_size==100000; (p/'write').write_bytes(b'test')", str(mount))
            assert (bucket / "library/write").read_bytes() == b"test"
            print("FUSE read, write and drain passed")
        else:
            mount.mkdir()
            (mount / "existing").write_text("preserve")
            run("run", sys.executable, "-c", "import sys;open(sys.argv[1],'w').close()", str(root / "ran"), failure=True)
            assert not (root / "ran").exists()
            print("Verified unsafe launch was blocked (set TEST_FUSE=1 on a mount-capable Linux host)")
        # Exercise the same VFS cache and private RC socket without kernel mount privileges.
        store = runpy.run_path(str(launcher))["Store"](row | {"cache": str(root / "vfs-cache")})
        store.env.update(AWS_ACCESS_KEY_ID="local-test", AWS_SECRET_ACCESS_KEY="testsecret")
        store.sock = str(root / "rc.sock")
        sockpath = str(root / "dav.sock")
        server = subprocess.Popen(["rclone", "serve", "webdav", store.remote, "--addr=unix://" + sockpath,
                                   *store.vfs_flags()], env=store.env)
        try:
            for _ in range(100):
                if os.path.exists(sockpath):
                    break
                time.sleep(.1)
            def dav(method, path, data=None):
                connection = http.client.HTTPConnection("localhost", timeout=10)
                connection.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                connection.sock.settimeout(10)
                connection.sock.connect(sockpath)
                connection.request(method, path, data)
                response = connection.getresponse()
                body = response.read()
                connection.close()
                assert 200 <= response.status < 300, (response.status, body)
                return body
            assert dav("GET", "/sample.bin") == data
            dav("PUT", "/uploaded.bin", b"write-through")
            store.live = lambda: server.poll() is None
            store.flush()
            assert (bucket / "library/uploaded.bin").read_bytes() == b"write-through"
            print("VFS read, write, private control socket and upload drain passed", flush=True)
        finally:
            server.terminate()
            server.wait(timeout=15)
        staged = root / "staged"
        config.write_text(json.dumps([row | {"mount": str(staged), "cache": str(root / "stage-cache")}]))
        run("stage", sys.executable, "-c", "import pathlib,sys,os; assert 'AWS_SECRET_ACCESS_KEY' not in os.environ; "
            "p=pathlib.Path(sys.argv[1]); assert (p/'sample.bin').stat().st_size==100000; "
            "(p/'sample.bin').rename(p/'new.bin')", str(staged))
        restored = root / "restored"
        config.write_text(json.dumps([row | {"mount": str(restored), "cache": str(root / "restore-cache")}]))
        run("stage", sys.executable, "-c", "pass")
        assert (restored / "new.bin").read_bytes() == data and not (restored / "sample.bin").exists()
        print("Staged launch, credential isolation, snapshot commit and clean restore passed", flush=True)
        config.write_text(json.dumps([row]))
    finally:
        proc.terminate()
        proc.wait(timeout=10)
