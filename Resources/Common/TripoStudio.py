# /// script
# requires-python = ">=3.11"
# dependencies = ["httpx[socks]==0.28.1", "mcp==1.26.0", "pywin32==311"]
# ///

import asyncio
import hashlib
import json
import logging
import mimetypes
import os
import shutil
import struct
import subprocess
import sys
import time
import webbrowser
from datetime import timedelta
from pathlib import Path
from urllib.parse import parse_qs, urlsplit

import httpx
import win32crypt
from mcp import ClientSession
from mcp.client.auth import OAuthClientProvider, TokenStorage
from mcp.client.streamable_http import streamable_http_client
from mcp.shared.auth import (
    OAuthClientInformationFull, OAuthClientMetadata, OAuthMetadata, OAuthToken, ProtectedResourceMetadata,
)
from pydantic import AnyUrl


ENDPOINT = "https://msapi.tripo3d.ai/mcp"
OAUTH_ISSUER = "https://oauth.tripo3d.ai"
CALLBACK_PORT = 58339
MAX_MODEL_BYTES = 256 * 1024 * 1024
GLB_DECODER_PACKAGES = (
    "@gltf-transform/core@4.2.1",
    "@gltf-transform/extensions@4.2.1",
    "@gltf-transform/functions@4.2.1",
    "meshoptimizer@0.25.0",
)


class StudioError(Exception):
    pass


class StudioToolError(StudioError):
    def __init__(self, name, payload):
        self.action = payload.get("action")
        code = payload.get("code")
        suffix = f" ({code})" if isinstance(code, int) or (
            isinstance(code, str) and code.replace("_", "").isalnum() and len(code) <= 48
        ) else ""
        super().__init__(f"Tripo Studio rejected {name.removeprefix('tripo_')}{suffix}.")


class Cancelled(StudioError):
    pass


class CredentialStorage(TokenStorage):
    def __init__(self, path):
        self.path = path
        self.data = {}
        if path.exists():
            try:
                _, plaintext = win32crypt.CryptUnprotectData(path.read_bytes(), None, None, None, 1)
                self.data = json.loads(plaintext)
            except Exception:
                # 本机凭据不可读时由 Studio 重新授权。
                self.data = {}

    def save(self, key, value):
        self.data[key] = value.model_dump(mode="json")
        self.path.parent.mkdir(parents=True, exist_ok=True)
        encrypted = win32crypt.CryptProtectData(
            json.dumps(self.data).encode(), "Tripo Studio", None, None, None, 1
        )
        temporary = self.path.with_name(f"{self.path.name}.{os.getpid()}.tmp")
        temporary.write_bytes(encrypted)
        temporary.replace(self.path)

    async def get_tokens(self):
        return OAuthToken.model_validate(self.data["tokens"]) if "tokens" in self.data else None

    async def set_tokens(self, tokens):
        self.data["access_expires_at"] = time.time() + tokens.expires_in if tokens.expires_in is not None else None
        self.save("tokens", tokens)

    @property
    def access_expires_at(self):
        return self.data.get("access_expires_at")

    async def get_client_info(self):
        return OAuthClientInformationFull.model_validate(self.data["client"]) if "client" in self.data else None

    async def set_client_info(self, client_info):
        self.save("client", client_info)


class StudioOAuthClient(OAuthClientProvider):
    async def _initialize(self):
        await super()._initialize()
        self.context.token_expiry_time = self.context.storage.access_expires_at
        # A new Generate process must be able to refresh before its first MCP request.
        self.context.oauth_metadata = OAuthMetadata(
            issuer=OAUTH_ISSUER,
            authorization_endpoint=f"{OAUTH_ISSUER}/oauth2/auth",
            token_endpoint=f"{OAUTH_ISSUER}/oauth2/token",
        )
        self.context.protected_resource_metadata = ProtectedResourceMetadata(
            resource=ENDPOINT, authorization_servers=[OAUTH_ISSUER],
        )

    async def _perform_authorization(self):
        # Studio advertises asset scopes at the MCP endpoint and offline access at the OAuth issuer.
        scopes = (self.context.client_metadata.scope or "").split()
        self.context.client_metadata.scope = " ".join(dict.fromkeys([*scopes, "offline_access"]))
        return await super()._perform_authorization()


class StudioJob:
    def __init__(self, directory):
        self.directory = directory
        self.status_path = directory / "status.json"
        self.callback_server = None
        self.callback_query = None
        self.timeout = 90
        self.pending_path = None
        self.pending_task = None

    def status(self, phase, message, task_id=None):
        if task_id is None and self.pending_task:
            task_id = self.pending_task["task_id"]
        temporary = self.status_path.with_suffix(".tmp")
        temporary.write_text(json.dumps({"phase": phase, "message": message, "task_id": task_id}), encoding="utf-8")
        temporary.replace(self.status_path)

    def cancelled(self):
        return (self.directory / "cancel").exists()

    def check_cancel(self):
        if self.cancelled():
            raise Cancelled("Studio workflow stopped in Unreal.")

    def remember_task(self, task, stage):
        self.pending_task = {"task_id": task["task_id"], "stage": stage}
        if self.pending_path:
            temporary = self.pending_path.with_suffix(f".{os.getpid()}.tmp")
            temporary.write_text(json.dumps(self.pending_task), encoding="utf-8")
            temporary.replace(self.pending_path)

    def clear_task(self):
        if self.pending_path:
            self.pending_path.unlink(missing_ok=True)

    @staticmethod
    def job_fingerprint(job):
        options = {key: job[key] for key in
                   ("model", "texture", "pbr", "texture_quality", "face_limit", "orientation") if key in job}
        if job["views"]:
            options["views"] = {view: hashlib.sha256(Path(path).read_bytes()).hexdigest() for view, path in job["views"].items()}
        else:
            options["prompt"] = job["prompt"]
        return hashlib.sha256(json.dumps(options, sort_keys=True).encode()).hexdigest()

    async def receive_callback(self, reader, writer):
        try:
            request = (await asyncio.wait_for(reader.readline(), 3)).decode("ascii").split()
            if len(request) != 3 or request[0] != "GET":
                return
            url = urlsplit(request[1])
            query = parse_qs(url.query)
            if url.path == "/callback" and not self.callback_query.done() and ("code" in query or "error" in query):
                self.callback_query.set_result(query)
                body = b"Return to Unreal Engine to see your Tripo Studio authorization status."
                writer.write(b"HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nConnection: close\r\n\r\n" + body)
                await writer.drain()
        except (TimeoutError, UnicodeError, ConnectionError):
            pass
        finally:
            writer.close()

    async def open_login(self, url):
        self.check_cancel()
        self.callback_query = asyncio.get_running_loop().create_future()
        try:
            self.callback_server = await asyncio.start_server(self.receive_callback, "127.0.0.1", CALLBACK_PORT)
        except OSError:
            raise StudioError("Could not open the local Studio sign-in callback. Finish any other Studio sign-in first.") from None
        if urlsplit(url).scheme != "https" or not webbrowser.open(url):
            raise StudioError("Could not open the Tripo Studio sign-in page.")
        self.status("auth", "Sign in to Tripo Studio in your browser and allow Unreal Engine access.")

    async def complete_login(self):
        for _ in range(600):
            self.check_cancel()
            if self.callback_query.done():
                query = self.callback_query.result()
                if "code" not in query:
                    raise StudioError("Tripo Studio authorization was declined.")
                self.status("auth_exchange", "Finishing Tripo Studio authorization…")
                return query["code"][0], query.get("state", [None])[0]
            await asyncio.sleep(0.5)
        raise StudioError("Tripo Studio sign-in timed out.")

    async def tool(self, session, name, arguments):
        result = await session.call_tool(name, arguments, read_timeout_seconds=timedelta(seconds=self.timeout))
        payload = result.structuredContent
        if not isinstance(payload, dict) and len(result.content) == 1 and result.content[0].type == "text":
            try:
                payload = json.loads(result.content[0].text)
            except ValueError:
                pass
        if result.isError or not isinstance(payload, dict):
            details = payload.get("error", payload) if isinstance(payload, dict) else {}
            raise StudioToolError(name, details if isinstance(details, dict) else {})
        return payload

    async def upload(self, session, transfers, filename):
        self.check_cancel()
        path = Path(filename)
        content_type = mimetypes.guess_type(path.name)[0]
        size = path.stat().st_size
        if content_type not in ("image/png", "image/jpeg", "image/webp") or not 0 < size <= 20 * 1024 * 1024:
            raise StudioError("Choose a PNG, JPEG or WebP design image up to 20 MiB.")
        data = path.read_bytes()
        if len(data) != size:
            raise StudioError("A design image changed during upload preparation.")
        grant = (await self.tool(session, "tripo_create_image_upload_grant",
            {"content_type": content_type, "size_bytes": size}))["upload_grant"]
        self.check_cancel()
        url = grant["upload_url"]
        headers = grant["required_headers"]
        if urlsplit(url).scheme != "https" or any(
            key.lower() == "content-type" and value != content_type for key, value in headers.items()
        ):
            raise StudioError("Studio returned an invalid image upload grant.")
        response = await transfers.put(url, headers=headers, content=data)
        if not response.is_success:
            raise StudioError(f"Studio image upload failed (HTTP {response.status_code}).")
        return grant["object_key"]

    async def create_task(self, session, operation, arguments):
        self.check_cancel()
        try:
            return (await self.tool(session, operation, arguments))["task"]
        except StudioToolError as error:
            if error.action != "recover_task":
                raise
            lookup = await self.tool(session, "tripo_get_model_task_by_idempotency_key", {
                "creation_tool": operation,
                "idempotency_key": arguments["idempotency_key"],
            })
            if lookup.get("found") and lookup.get("task") and not lookup.get("admission_unconfirmed"):
                return lookup["task"]
            raise StudioError("Studio could not confirm task admission. Check Studio before generating again.") from None
        except Exception:
            raise StudioError("Studio task submission was interrupted. Check Studio before generating again.") from None

    async def wait_task(self, session, task, label):
        task_id = task["task_id"]
        deadline = asyncio.get_running_loop().time() + 900
        while task["status"] in {"admitting", "accept", "submit"}:
            if self.cancelled():
                if task["status"] == "admitting":
                    raise Cancelled("Unreal stopped waiting. Studio has not confirmed whether the task started.")
                try:
                    task = (await self.tool(session, "tripo_cancel_model_task", {"task_id": task_id}))["task"]
                except StudioError:
                    raise Cancelled("Unreal stopped waiting. Check the task in Studio to confirm cancellation.") from None
                if task["status"] == "cancel":
                    raise Cancelled("The Tripo Studio task was cancelled.")
                raise Cancelled("Unreal stopped waiting. Check the task in Studio to confirm cancellation.")
            if asyncio.get_running_loop().time() > deadline:
                raise StudioError(f"Stopped waiting for Studio task {task_id}. Check its status in Studio before resubmitting.")
            self.status("running", label, task_id)
            for _ in range(10):
                if self.cancelled():
                    break
                await asyncio.sleep(0.5)
            task = (await self.tool(session, "tripo_get_model_task", {"task_id": task_id}))["task"]
        if task["status"] != "success":
            self.clear_task()
            raise StudioError(f"Tripo Studio did not complete task {task_id}.")
        self.check_cancel()
        return task

    async def download(self, transfers, url):
        if urlsplit(url).scheme != "https":
            raise StudioError("Studio did not return an HTTPS model URL.")
        temporary = self.directory / "model.part"
        written = 0
        try:
            async with transfers.stream("GET", url) as response:
                if not response.is_success:
                    raise StudioError(f"Studio model download failed (HTTP {response.status_code}).")
                with temporary.open("wb") as file:
                    async for chunk in response.aiter_bytes(128 * 1024):
                        self.check_cancel()
                        written += len(chunk)
                        if written > MAX_MODEL_BYTES:
                            raise StudioError("The Studio model exceeds the 256 MiB preview limit.")
                        file.write(chunk)
            with temporary.open("rb") as file:
                header = file.read(12)
            if len(header) != 12 or struct.unpack("<4sII", header) != (b"glTF", 2, written):
                raise StudioError("Studio returned a file that is not valid GLB 2.0.")
            temporary.replace(self.directory / "model.glb")
        finally:
            temporary.unlink(missing_ok=True)

    async def run_decoder_command(self, *arguments):
        process = await asyncio.create_subprocess_exec(
            *arguments, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL, creationflags=subprocess.CREATE_NO_WINDOW,
        )
        try:
            for _ in range(240):
                self.check_cancel()
                try:
                    if await asyncio.wait_for(process.wait(), 0.5) == 0:
                        return
                    raise StudioError("The local GLB decoder could not prepare the Studio model.")
                except TimeoutError:
                    pass
            raise StudioError("The local GLB decoder timed out.")
        finally:
            if process.returncode is None:
                process.kill()
                await process.wait()

    async def normalize_glb(self):
        model = self.directory / "model.glb"
        with model.open("rb") as stream:
            stream.seek(12)
            chunk_size, chunk_type = struct.unpack("<II", stream.read(8))
            if chunk_type != 0x4E4F534A or chunk_size > model.stat().st_size - 20:
                raise StudioError("Studio returned invalid GLB metadata.")
            metadata = json.loads(stream.read(chunk_size))
        extensions = set(metadata.get("extensionsUsed", []))
        if not extensions.intersection({"EXT_meshopt_compression", "KHR_mesh_quantization"}):
            return
        if sum(buffer["byteLength"] for buffer in metadata.get("buffers", [])) > MAX_MODEL_BYTES:
            raise StudioError("The decoded Studio model exceeds the 256 MiB preview limit.")
        path = shutil.which("node")
        if not path:
            raise StudioError("Node.js is required to decode this Studio model for the Unreal viewport.")
        node = Path(path)
        decoder = self.directory.parent / "GlbDecoder"
        packages = decoder / "node_modules"
        if not all((packages / package.rsplit("@", 1)[0] / "package.json").exists() for package in GLB_DECODER_PACKAGES):
            npm = node.parent / "node_modules" / "npm" / "bin" / "npm-cli.js"
            if not npm.is_file():
                raise StudioError("The Node.js installation needs npm to set up the Studio GLB decoder.")
            decoder.mkdir(exist_ok=True)
            self.status("running", "Setting up the local GLB decoder…")
            await self.run_decoder_command(str(node), str(npm), "install", "--prefix", str(decoder),
                                           "--save-exact", "--ignore-scripts", "--no-audit", "--no-fund", *GLB_DECODER_PACKAGES)
        self.status("running", "Decoding the Studio model for Unreal…")
        temporary = self.directory / "decoded.glb"
        try:
            await self.run_decoder_command(str(node), str(Path(__file__).with_name("StudioGlb.mjs")),
                                           str(decoder), str(model), str(temporary))
            if temporary.stat().st_size > MAX_MODEL_BYTES:
                raise StudioError("The decoded Studio model exceeds the 256 MiB preview limit.")
            temporary.replace(model)
        finally:
            temporary.unlink(missing_ok=True)

    async def generate(self, job, session, transfers):
        views = job["views"]
        model = job["model"]
        face_limit = job.get("face_limit")
        # Studio 的网格面数范围与 API 档案可能不同，提交前报告差异。
        face_ranges = {
            "v3.0-20250812": (20_000, 1_000_000),
            "v3.1-20260211": (20_000, 1_000_000),
            "v3.5-20261108": (20_000, 2_000_000),
            "Nexus-v1.0-20260214": (500, 20_000),
            "Nexus-v2.0-20260801": (500, 25_000),
        }
        limits = face_ranges.get(model)
        if face_limit is not None and limits and not limits[0] <= face_limit <= limits[1]:
            raise StudioError(f"Studio model {model} supports a face limit of {limits[0]:,} to {limits[1]:,}.")
        if not views and not 1 <= len(job["prompt"]) <= 2000:
            raise StudioError("Tripo Studio accepts a description of 1 to 2,000 characters.")
        if len(views) > 1 and "front" not in views:
            raise StudioError("Add a front image to generate a model from multiple design views.")
        uploaded = {}
        for index, (view, filename) in enumerate(views.items(), start=1):
            self.status("running", f"Uploading Studio design image {index} of {len(views)}…")
            uploaded[view] = await self.upload(session, transfers, filename)
        arguments = {key: job[key] for key in ("texture", "pbr", "face_limit", "texture_quality") if key in job}
        arguments.update(family="smart_mesh" if model.startswith("Nexus-") else "hd",
                         model_version=model, quad=False, idempotency_key=self.directory.name)
        if not uploaded:
            name = "tripo_text_to_model"
            arguments["prompt_text"] = job["prompt"]
        elif len(uploaded) == 1:
            name = "tripo_image_to_model"
            arguments["image_key"] = next(iter(uploaded.values()))
        else:
            name = "tripo_multiview_to_model"
            arguments.update(uploaded)
        self.status("running", "Submitting the Tripo Studio model task…")
        task = await self.create_task(session, name, arguments)
        self.remember_task(task, "model")
        await self.complete_model(job, session, transfers, task)

    async def complete_model(self, job, session, transfers, task):
        task = await self.wait_task(session, task, "Generating in Tripo Studio…")
        model_id = task["model_ids"][0]
        asset = (await self.tool(session, "tripo_get_model_asset", {"model_id": model_id}))["model"]
        url = asset.get("model_url", "")
        orientation = job.get("orientation")
        if orientation or not urlsplit(url).path.lower().endswith(".glb"):
            options = {"source_model_id": model_id, "format": "glb", "idempotency_key": task["task_id"] + "-glb"}
            if orientation:
                options["export_orientation"] = orientation
            task = await self.create_task(session, "tripo_export_model", options)
            self.remember_task(task, "export")
            await self.complete_export(session, transfers, task)
            return
        self.status("running", "Downloading the Tripo Studio model…")
        await self.download(transfers, url)

    async def complete_export(self, session, transfers, task):
        task = await self.wait_task(session, task, "Exporting GLB in Tripo Studio…")
        export = await self.tool(session, "tripo_get_model_export", {"export_id": task["export_id"]})
        self.status("running", "Downloading the Tripo Studio model…")
        await self.download(transfers, export["export"]["download_url"])

    async def run(self):
        job = json.loads((self.directory / "job.json").read_text(encoding="utf-8"))
        if job["endpoint"] != ENDPOINT:
            raise StudioError("Set the Tripo Studio profile endpoint to https://msapi.tripo3d.ai/mcp.")
        self.timeout = job.get("timeout_seconds", 90)
        self.check_cancel()
        if job.get("asset_id"):
            fingerprint = self.job_fingerprint(job)
            self.pending_path = self.directory.parent / "Pending" / f"{job['asset_id']}-{fingerprint}.json"
            self.pending_path.parent.mkdir(exist_ok=True)
            if self.pending_path.exists():
                self.pending_task = json.loads(self.pending_path.read_text(encoding="utf-8"))
        await self.connect(job)
        await self.normalize_glb()
        self.clear_task()

    def oauth_client(self, storage):
        return StudioOAuthClient(
            server_url=ENDPOINT, storage=storage,
            client_metadata=OAuthClientMetadata(
                client_name="WHFramework Asset Editor",
                redirect_uris=[AnyUrl(f"http://127.0.0.1:{CALLBACK_PORT}/callback")],
                grant_types=["authorization_code", "refresh_token"], response_types=["code"],
                token_endpoint_auth_method="none",
            ),
            redirect_handler=self.open_login, callback_handler=self.complete_login,
        )

    async def connect(self, job):
        storage = CredentialStorage(self.directory.parents[2] / "Config" / "AI" / "TripoStudio.dat")
        oauth = self.oauth_client(storage)
        self.status("running", "Connecting to Tripo Studio…")
        try:
            async with httpx.AsyncClient(auth=oauth, timeout=self.timeout) as client, httpx.AsyncClient(timeout=self.timeout) as transfers:
                async with streamable_http_client(ENDPOINT, http_client=client) as (read, write, _):
                    async with ClientSession(read, write) as session:
                        await session.initialize()
                        if not self.pending_task:
                            await self.generate(job, session, transfers)
                        else:
                            self.status("running", "Reconnecting to the existing Tripo Studio task…")
                            result = await self.tool(session, "tripo_get_model_task", {"task_id": self.pending_task["task_id"]})
                            if self.pending_task["stage"] == "export":
                                await self.complete_export(session, transfers, result["task"])
                            else:
                                await self.complete_model(job, session, transfers, result["task"])
        finally:
            if self.callback_server:
                self.callback_server.close()
                await self.callback_server.wait_closed()


async def main(directory):
    logging.disable(logging.CRITICAL)
    job = StudioJob(directory)

    def failure_message(error):
        while isinstance(error, BaseExceptionGroup):
            error = error.exceptions[0]
        return f"The Tripo Studio connection ended ({type(error).__name__}). Check Studio before resubmitting."

    try:
        for attempt in range(4):
            try:
                await job.run()
                break
            except Exception as error:
                transient = isinstance(error, (httpx.TransportError, TimeoutError)) or (
                    isinstance(error, BaseExceptionGroup) and
                    error.subgroup((httpx.TransportError, TimeoutError)) is not None
                )
                if not transient or not job.pending_task or attempt == 3:
                    raise
                job.status("running", "Reconnecting to the existing Tripo Studio task…")
                await asyncio.sleep(2 ** (attempt + 1))
    except Cancelled as error:
        job.clear_task()
        job.status("cancelled", str(error))
    except StudioError as error:
        job.status("error", str(error))
    except ExceptionGroup as errors:
        studio = errors.subgroup(StudioError)
        while isinstance(studio, BaseExceptionGroup):
            studio = studio.exceptions[0]
        if isinstance(studio, StudioError):
            job.status("cancelled" if isinstance(studio, Cancelled) else "error", str(studio))
        else:
            job.status("error", failure_message(errors))
    except Exception as error:
        job.status("error", failure_message(error))
    else:
        job.status("success", "Tripo Studio model downloaded.")


if __name__ == "__main__":
    asyncio.run(main(Path(sys.argv[1])))
