#!/usr/bin/env python3
"""
Submit a command/GUI job to xcm_win7_agent.exe running inside the Windows 7 SP1 x64 VM
via the shared <repo>/vm_share directory (mounted as Z:\\ inside Windows 7).
"""
import argparse
import os
import struct
import sys
import time
import zlib

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
VM_SHARE = os.path.join(REPO_ROOT, "vm_share")


def bmp24_to_png(bmp_path: str, png_path: str) -> bool:
    """Zero-dependency 24-bit uncompressed BMP -> PNG converter for viewing screenshots."""
    with open(bmp_path, "rb") as f:
        data = f.read()
    if len(data) < 54 or data[:2] != b"BM":
        return False
    bf_off = struct.unpack_from("<I", data, 10)[0]
    w, h, planes, bpp, comp = struct.unpack_from("<iiHHI", data, 18)
    if planes != 1 or bpp != 24 or comp != 0 or w <= 0 or h == 0:
        return False
    bottom_up = h > 0
    abs_h = abs(h)
    stride = (w * 3 + 3) & ~3
    raw_rows = []
    for y in range(abs_h):
        src_y = (abs_h - 1 - y) if bottom_up else y
        row_off = bf_off + src_y * stride
        bgr = data[row_off : row_off + w * 3]
        # Filter byte 0 (None) + BGR -> RGB
        rgb = bytearray(1 + w * 3)
        rgb[1::3] = bgr[2::3]
        rgb[2::3] = bgr[1::3]
        rgb[3::3] = bgr[0::3]
        raw_rows.append(bytes(rgb))
    idat_payload = zlib.compress(b"".join(raw_rows), 6)

    def png_chunk(tag: bytes, body: bytes) -> bytes:
        crc = zlib.crc32(tag + body) & 0xFFFFFFFF
        return struct.pack(">I", len(body)) + tag + body + struct.pack(">I", crc)

    ihdr = struct.pack(">IIBBBBB", w, abs_h, 8, 2, 0, 0, 0)
    png_bytes = (
        b"\x89PNG\r\n\x1a\n"
        + png_chunk(b"IHDR", ihdr)
        + png_chunk(b"IDAT", idat_payload)
        + png_chunk(b"IEND", b"")
    )
    with open(png_path, "wb") as f:
        f.write(png_bytes)
    return True


def main() -> int:
    ap = argparse.ArgumentParser(description="Run command inside Windows 7 SP1 x64 VM via vm_share")
    ap.add_argument("--cmd", required=True, help="Windows command line to execute")
    ap.add_argument("--workdir", default=r"Z:\stage", help="Working directory inside Windows 7")
    ap.add_argument("--env", default="", help="Semicolon-separated KEY=VAL environment overrides")
    ap.add_argument("--timeout-ms", type=int, default=120000, help="Process timeout in milliseconds")
    ap.add_argument("--screenshot-ms", type=int, default=0, help="Capture desktop screenshot after N ms")
    ap.add_argument("--close-graceful", action="store_true", help="Send WM_CLOSE on timeout before killing")
    ap.add_argument("--png-out", default="", help="Optional host path to write converted PNG screenshot")
    args = ap.parse_args()

    job_id = f"job_{int(time.time() * 1000)}_{os.getpid()}"
    jobs_dir = os.path.join(VM_SHARE, "jobs")
    res_dir = os.path.join(VM_SHARE, "results")
    os.makedirs(jobs_dir, exist_ok=True)
    os.makedirs(res_dir, exist_ok=True)

    job_body = (
        f"id={job_id}\n"
        f"cmd={args.cmd}\n"
        f"workdir={args.workdir}\n"
        f"env={args.env}\n"
        f"timeout_ms={args.timeout_ms}\n"
        f"screenshot_after_ms={args.screenshot_ms}\n"
        f"close_graceful={1 if args.close_graceful else 0}\n"
    )
    tmp_job = os.path.join(jobs_dir, f"{job_id}.tmp")
    final_job = os.path.join(jobs_dir, f"{job_id}.job")
    with open(tmp_job, "w", encoding="utf-8", newline="\n") as f:
        f.write(job_body)
    os.replace(tmp_job, final_job)

    done_path = os.path.join(res_dir, f"{job_id}.done")
    out_path = os.path.join(res_dir, f"{job_id}.stdout.txt")
    err_path = os.path.join(res_dir, f"{job_id}.stderr.txt")
    bmp_path = os.path.join(res_dir, f"{job_id}.bmp")

    deadline = time.time() + (args.timeout_ms / 1000.0) + 20.0
    while time.time() < deadline:
        if os.path.exists(done_path):
            break
        time.sleep(0.2)
    else:
        print(f"[win7_vm_run] ERROR: Timed out waiting for {done_path} (is xcm_win7_agent.exe running?)", file=sys.stderr)
        return 124

    meta = {}
    with open(done_path, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            if "=" in line:
                k, v = line.strip().split("=", 1)
                meta[k] = v

    if os.path.exists(out_path):
        with open(out_path, "r", encoding="utf-8", errors="replace") as f:
            txt = f.read()
            if txt:
                sys.stdout.write(txt)
                if not txt.endswith("\n"):
                    sys.stdout.write("\n")

    if os.path.exists(err_path):
        with open(err_path, "r", encoding="utf-8", errors="replace") as f:
            txt = f.read()
            if txt:
                sys.stderr.write(txt)
                if not txt.endswith("\n"):
                    sys.stderr.write("\n")

    if os.path.exists(bmp_path):
        png_dst = args.png_out if args.png_out else os.path.join(res_dir, f"{job_id}.png")
        if bmp24_to_png(bmp_path, png_dst):
            print(f"[win7_vm_run] Screenshot saved: {png_dst}")

    print(
        f"[win7_vm_run] Summary: status={meta.get('status')} "
        f"exit_code={meta.get('exit_code')} ({meta.get('exit_hex')}) "
        f"timed_out={meta.get('timed_out')} elapsed_ms={meta.get('elapsed_ms')}"
    )

    if meta.get("status") != "ok":
        return 125
    if meta.get("timed_out") == "1" and args.close_graceful:
        return 0
    return int(meta.get("exit_code", "1")) & 0xFF if int(meta.get("exit_code", "1")) != 0 else 0


if __name__ == "__main__":
    sys.exit(main())
