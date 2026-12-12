"""Decompress a Nasdaq gzip archive or an HTTP byte prefix to BinaryFILE."""

import argparse
import gzip
import hashlib
import json
from pathlib import Path
import shutil


CHUNK_SIZE = 1024 * 1024


def decompress_prefix(source, output):
    pending = b""
    frames = 0
    last_timestamp = None
    terminator = False
    with gzip.open(source, "rb") as archive:
        while not terminator:
            try:
                chunk = archive.read1(CHUNK_SIZE)
            except EOFError:
                break  # An HTTP byte prefix omits the gzip trailer.
            if not chunk:
                break
            pending += chunk
            offset = 0
            while offset + 2 <= len(pending):
                size = int.from_bytes(pending[offset:offset + 2], "big")
                end = offset + 2 + size
                if end > len(pending):
                    break
                if size == 0:
                    offset = end
                    terminator = True
                    if offset != len(pending) or archive.read1(1):
                        raise ValueError("data follows the BinaryFILE terminator")
                    break
                if size >= 11:
                    last_timestamp = int.from_bytes(pending[offset + 7:offset + 13], "big")
                frames += 1
                offset = end
            output.write(pending[:offset])
            pending = pending[offset:]
    return {
        "frames": frames,
        "last_timestamp_ns": last_timestamp,
        "binaryfile_terminator": terminator,
        "discarded_partial_frame_bytes": len(pending),
    }


def digest(path, name):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, name).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--prefix", action="store_true", help="allow truncated gzip and trim the last partial frame")
    parser.add_argument("--md5", help="published checksum for a complete archive")
    args = parser.parse_args()
    if args.md5 and args.prefix:
        parser.error("--md5 requires a complete archive")
    if args.md5 and digest(args.archive, "md5") != args.md5.lower():
        parser.error("archive MD5 differs from the published checksum")

    with args.output.open("xb") as output:
        try:
            if args.prefix:
                details = decompress_prefix(args.archive, output)
            else:
                with gzip.open(args.archive, "rb") as archive:
                    shutil.copyfileobj(archive, output, CHUNK_SIZE)
                details = {}
        except BaseException:
            output.close()
            args.output.unlink()
            raise

    print(json.dumps({
        "archive": args.archive.name,
        "archive_bytes": args.archive.stat().st_size,
        "archive_sha256": digest(args.archive, "sha256"),
        "published_md5_verified": args.md5,
        "prefix": args.prefix,
        "binaryfile": args.output.name,
        "binaryfile_bytes": args.output.stat().st_size,
        "binaryfile_sha256": digest(args.output, "sha256"),
        **details,
    }, indent=2))


if __name__ == "__main__":
    main()
