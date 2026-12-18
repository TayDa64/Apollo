#!/usr/bin/env python3
"""Pure-stdlib S3-compatible multipart uploader for Cloudflare R2 release assets.

Uploads Apollo release binaries (ApolloSetup-v1.0.0.exe, Apollo-Offline-Models-v1.0.0.zip,
manifest.json, model_pack_manifest.json) to private Cloudflare R2 storage using AWS SigV4
multipart uploads (64 MiB parts by default, supporting objects up to 5 TiB with zero
external dependencies).

Credentials are read strictly from environment variables (never hardcoded):
  - R2_ACCOUNT_ID          (default: 0432c91c8a84c15d48ae6cecb37b00ca)
  - R2_BUCKET              (default: apollo-downloads)
  - R2_ACCESS_KEY_ID       (required)
  - R2_SECRET_ACCESS_KEY   (required)
"""

from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import hmac
import http.client
import os
import sys
import time
import urllib.parse
import xml.etree.ElementTree as ET
from xml.sax.saxutils import escape as xml_escape
from pathlib import Path
from typing import Dict, List, Optional, Tuple

DEFAULT_ACCOUNT_ID = "0432c91c8a84c15d48ae6cecb37b00ca"
DEFAULT_BUCKET = "apollo-downloads"
DEFAULT_PART_SIZE_MB = 64
SINGLE_PUT_THRESHOLD_BYTES = 50 * 1024 * 1024  # 50 MiB
MAX_RETRIES = 4


def _hmac_sha256(key: bytes, msg: str) -> bytes:
    return hmac.new(key, msg.encode("utf-8"), hashlib.sha256).digest()


def _sigv4_headers(
    method: str,
    host: str,
    canonical_uri: str,
    query_params: Dict[str, str],
    payload_sha256: str,
    access_key: str,
    secret_key: str,
    extra_headers: Optional[Dict[str, str]] = None,
) -> Dict[str, str]:
    now = dt.datetime.now(dt.timezone.utc)
    amz_date = now.strftime("%Y%m%dT%H%M%SZ")
    date_stamp = now.strftime("%Y%m%d")
    region = "auto"
    service = "s3"

    headers: Dict[str, str] = {
        "host": host,
        "x-amz-content-sha256": payload_sha256,
        "x-amz-date": amz_date,
    }
    if extra_headers:
        for k, v in extra_headers.items():
            headers[k.lower()] = v

    sorted_header_keys = sorted(headers.keys())
    canonical_headers = "".join(f"{k}:{headers[k].strip()}\n" for k in sorted_header_keys)
    signed_headers = ";".join(sorted_header_keys)

    sorted_query = sorted(query_params.items(), key=lambda kv: (kv[0], kv[1]))
    canonical_query = "&".join(
        f"{urllib.parse.quote(k, safe='-_.~')}={urllib.parse.quote(v, safe='-_.~')}"
        for k, v in sorted_query
    )

    canonical_request = "\n".join(
        [
            method,
            canonical_uri,
            canonical_query,
            canonical_headers,
            signed_headers,
            payload_sha256,
        ]
    )
    credential_scope = f"{date_stamp}/{region}/{service}/aws4_request"
    string_to_sign = "\n".join(
        [
            "AWS4-HMAC-SHA256",
            amz_date,
            credential_scope,
            hashlib.sha256(canonical_request.encode("utf-8")).hexdigest(),
        ]
    )

    k_date = _hmac_sha256(("AWS4" + secret_key).encode("utf-8"), date_stamp)
    k_region = _hmac_sha256(k_date, region)
    k_service = _hmac_sha256(k_region, service)
    k_signing = _hmac_sha256(k_service, "aws4_request")
    signature = hmac.new(k_signing, string_to_sign.encode("utf-8"), hashlib.sha256).hexdigest()

    headers["authorization"] = (
        f"AWS4-HMAC-SHA256 Credential={access_key}/{credential_scope}, "
        f"SignedHeaders={signed_headers}, Signature={signature}"
    )
    return headers


def _r2_request(
    method: str,
    host: str,
    bucket: str,
    object_key: str,
    query_params: Dict[str, str],
    body: bytes,
    access_key: str,
    secret_key: str,
    extra_headers: Optional[Dict[str, str]] = None,
    timeout: int = 300,
) -> Tuple[int, Dict[str, str], bytes]:
    quoted_key = "/".join(urllib.parse.quote(seg, safe="-_.~") for seg in object_key.lstrip("/").split("/"))
    canonical_uri = f"/{urllib.parse.quote(bucket, safe='-_.~')}/{quoted_key}"
    payload_sha256 = hashlib.sha256(body).hexdigest()

    sorted_query = sorted(query_params.items(), key=lambda kv: (kv[0], kv[1]))
    qs = "&".join(
        f"{urllib.parse.quote(k, safe='-_.~')}={urllib.parse.quote(v, safe='-_.~')}"
        for k, v in sorted_query
    )
    path_with_query = f"{canonical_uri}?{qs}" if qs else canonical_uri

    last_err: Optional[Exception] = None
    for attempt in range(1, MAX_RETRIES + 1):
        req_headers = _sigv4_headers(
            method=method,
            host=host,
            canonical_uri=canonical_uri,
            query_params=query_params,
            payload_sha256=payload_sha256,
            access_key=access_key,
            secret_key=secret_key,
            extra_headers=extra_headers,
        )
        req_headers["content-length"] = str(len(body))
        conn = http.client.HTTPSConnection(host, timeout=timeout)
        try:
            conn.request(method, path_with_query, body=body, headers=req_headers)
            resp = conn.getresponse()
            resp_body = resp.read()
            resp_headers = {k.lower(): v for k, v in resp.getheaders()}
            if resp.status >= 500 and attempt < MAX_RETRIES:
                wait_s = 2 ** attempt
                print(f"[R2] HTTP {resp.status} on {method} {object_key}, retrying in {wait_s}s...", flush=True)
                time.sleep(wait_s)
                continue
            return resp.status, resp_headers, resp_body
        except Exception as exc:
            last_err = exc
            if attempt < MAX_RETRIES:
                wait_s = 2 ** attempt
                print(f"[R2] Network error ({exc}), retrying in {wait_s}s...", flush=True)
                time.sleep(wait_s)
            else:
                raise
        finally:
            conn.close()
    raise RuntimeError(f"Request failed after retries: {last_err}")


def _guess_content_type(path: Path) -> str:
    ext = path.suffix.lower()
    return {
        ".exe": "application/vnd.microsoft.portable-executable",
        ".zip": "application/zip",
        ".json": "application/json; charset=utf-8",
        ".sha256": "text/plain; charset=utf-8",
        ".txt": "text/plain; charset=utf-8",
    }.get(ext, "application/octet-stream")


def upload_file(
    local_path: Path,
    object_key: str,
    account_id: str,
    bucket: str,
    access_key: str,
    secret_key: str,
    part_size_bytes: int,
    content_type: Optional[str] = None,
) -> None:
    if not local_path.is_file():
        raise FileNotFoundError(f"Local file not found: {local_path}")

    host = f"{account_id}.r2.cloudflarestorage.com"
    total_bytes = local_path.stat().st_size
    ctype = content_type or _guess_content_type(local_path)
    t0 = time.monotonic()

    if total_bytes <= SINGLE_PUT_THRESHOLD_BYTES:
        print(f"[R2] Single PUT {local_path.name} ({total_bytes:,} B) -> r2://{bucket}/{object_key}", flush=True)
        data = local_path.read_bytes()
        status, headers, resp_body = _r2_request(
            method="PUT",
            host=host,
            bucket=bucket,
            object_key=object_key,
            query_params={},
            body=data,
            access_key=access_key,
            secret_key=secret_key,
            extra_headers={"content-type": ctype},
        )
        if status not in (200, 201):
            raise RuntimeError(f"PUT failed ({status}): {resp_body.decode('utf-8', errors='replace')}")
        elapsed = max(time.monotonic() - t0, 0.001)
        print(f"[R2] Uploaded {object_key} (ETag={headers.get('etag', '-')}, {elapsed:.1f}s)", flush=True)
        return

    total_parts = (total_bytes + part_size_bytes - 1) // part_size_bytes
    print(
        f"[R2] Multipart upload {local_path.name} ({total_bytes / (1024**3):.2f} GiB, "
        f"{total_parts} parts x {part_size_bytes // (1024**2)} MiB) -> r2://{bucket}/{object_key}",
        flush=True,
    )

    status, _, init_body = _r2_request(
        method="POST",
        host=host,
        bucket=bucket,
        object_key=object_key,
        query_params={"uploads": ""},
        body=b"",
        access_key=access_key,
        secret_key=secret_key,
        extra_headers={"content-type": ctype},
    )
    if status != 200:
        raise RuntimeError(f"CreateMultipartUpload failed ({status}): {init_body.decode('utf-8', errors='replace')}")

    root = ET.fromstring(init_body)
    upload_id = ""
    for elem in root.iter():
        if elem.tag.endswith("UploadId") and elem.text:
            upload_id = elem.text.strip()
            break
    if not upload_id:
        raise RuntimeError(f"Missing UploadId in R2 response: {init_body.decode('utf-8', errors='replace')}")

    etags: List[Tuple[int, str]] = []
    uploaded_bytes = 0
    try:
        with local_path.open("rb") as fh:
            for part_num in range(1, total_parts + 1):
                chunk = fh.read(part_size_bytes)
                if not chunk:
                    break
                p_status, p_headers, p_body = _r2_request(
                    method="PUT",
                    host=host,
                    bucket=bucket,
                    object_key=object_key,
                    query_params={"partNumber": str(part_num), "uploadId": upload_id},
                    body=chunk,
                    access_key=access_key,
                    secret_key=secret_key,
                )
                if p_status != 200:
                    raise RuntimeError(
                        f"UploadPart {part_num} failed ({p_status}): {p_body.decode('utf-8', errors='replace')}"
                    )
                etag = p_headers.get("etag", "")
                if not etag:
                    raise RuntimeError(f"Missing ETag on part {part_num}")
                etags.append((part_num, etag))
                uploaded_bytes += len(chunk)
                elapsed = max(time.monotonic() - t0, 0.001)
                mbps = (uploaded_bytes / (1024 * 1024)) / elapsed
                pct = (uploaded_bytes * 100.0) / total_bytes
                print(
                    f"  part {part_num}/{total_parts} ({pct:5.1f}% | {uploaded_bytes / (1024**2):,.1f} MiB | {mbps:.1f} MiB/s)",
                    flush=True,
                )

        parts_xml = "".join(
            f"<Part><PartNumber>{num}</PartNumber><ETag>{xml_escape(etag)}</ETag></Part>"
            for num, etag in etags
        )
        complete_payload = f"<CompleteMultipartUpload>{parts_xml}</CompleteMultipartUpload>".encode("utf-8")
        c_status, c_headers, c_body = _r2_request(
            method="POST",
            host=host,
            bucket=bucket,
            object_key=object_key,
            query_params={"uploadId": upload_id},
            body=complete_payload,
            access_key=access_key,
            secret_key=secret_key,
            extra_headers={"content-type": "application/xml"},
        )
        if c_status != 200:
            raise RuntimeError(
                f"CompleteMultipartUpload failed ({c_status}): {c_body.decode('utf-8', errors='replace')}"
            )
        h_status, h_headers, _ = _r2_request(
            method="HEAD",
            host=host,
            bucket=bucket,
            object_key=object_key,
            query_params={},
            body=b"",
            access_key=access_key,
            secret_key=secret_key,
        )
        if h_status != 200:
            raise RuntimeError(f"Post-upload HEAD verification failed ({h_status}) for {object_key}")
        remote_len = int(h_headers.get("content-length", "-1"))
        if remote_len != total_bytes:
            raise RuntimeError(
                f"Post-upload size mismatch for {object_key}: expected {total_bytes:,} B, got {remote_len:,} B"
            )
        elapsed = max(time.monotonic() - t0, 0.001)
        print(
            f"[R2] Completed & verified {object_key} ({remote_len:,} B in {elapsed:.1f}s, "
            f"avg {(total_bytes / (1024**2)) / elapsed:.1f} MiB/s)",
            flush=True,
        )
    except BaseException:
        print(f"[R2] Aborting multipart upload {upload_id} for {object_key}...", flush=True)
        try:
            _r2_request(
                method="DELETE",
                host=host,
                bucket=bucket,
                object_key=object_key,
                query_params={"uploadId": upload_id},
                body=b"",
                access_key=access_key,
                secret_key=secret_key,
            )
        except Exception as abort_exc:
            print(f"[R2] Warning: abort failed: {abort_exc}", flush=True)
        raise


def main(argv: List[str]) -> int:
    parser = argparse.ArgumentParser(description="Upload Apollo release files to Cloudflare R2 via S3 multipart API.")
    parser.add_argument("files", nargs="+", help="Pairs of local_path or local_path=object_key to upload.")
    parser.add_argument("--account-id", default=os.environ.get("R2_ACCOUNT_ID", DEFAULT_ACCOUNT_ID))
    parser.add_argument("--bucket", default=os.environ.get("R2_BUCKET", DEFAULT_BUCKET))
    parser.add_argument("--part-size-mb", type=int, default=DEFAULT_PART_SIZE_MB)
    args = parser.parse_args(argv)

    access_key = os.environ.get("R2_ACCESS_KEY_ID", "").strip()
    secret_key = os.environ.get("R2_SECRET_ACCESS_KEY", "").strip()
    if not access_key or not secret_key:
        print(
            "ERROR: R2_ACCESS_KEY_ID and R2_SECRET_ACCESS_KEY environment variables are required.",
            file=sys.stderr,
        )
        return 2

    part_size_bytes = max(args.part_size_mb, 5) * 1024 * 1024
    for spec in args.files:
        if "=" in spec:
            local_str, key = spec.split("=", 1)
        else:
            local_str = spec
            key = Path(spec).name
        upload_file(
            local_path=Path(local_str),
            object_key=key.strip(),
            account_id=args.account_id.strip(),
            bucket=args.bucket.strip(),
            access_key=access_key,
            secret_key=secret_key,
            part_size_bytes=part_size_bytes,
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
