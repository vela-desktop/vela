# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Durable pilot state and evidence journals."""

from datetime import datetime, UTC
import json
import math
import os
from pathlib import Path
import tempfile
import time

from . import BenchError


def atomic_json(path, value):
    """Publish only a complete file, then persist its directory entry."""
    path = Path(path)
    fd, temporary = tempfile.mkstemp(prefix=f".{path.name}.", dir=path.parent)
    replaced = False
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as stream:
            json.dump(value, stream, indent=2, sort_keys=True, allow_nan=False)
            stream.write("\n")
            stream.flush()
            os.fsync(stream.fileno())
        # This local CLI deliberately writes to the operator's chosen archive.
        # S8707 assumes an LLM/server boundary, which this program does not expose.
        os.replace(temporary, path)  # NOSONAR S8707: explicit local output path.
        replaced = True
        directory = os.open(path.parent, os.O_RDONLY | os.O_DIRECTORY)  # NOSONAR S8707: fsync that output's parent.
        try:
            os.fsync(directory)
        finally:
            os.close(directory)
    finally:
        if not replaced:
            Path(temporary).unlink(missing_ok=True)


def decode_json(raw):
    def reject_constant(value):
        raise BenchError(f"Non-finite JSON number: {value}")
    def unique_keys(pairs):
        result = {}
        for key, value in pairs:
            if key in result:
                raise BenchError(f"Duplicate JSON key: {key}")
            result[key] = value
        return result
    def finite_float(value):
        parsed = float(value)
        if not math.isfinite(parsed):
            raise BenchError("Non-finite JSON number")
        return parsed
    return json.loads(raw, parse_constant=reject_constant, parse_float=finite_float, object_pairs_hook=unique_keys)


def read_json(path):
    try:
        # Local input is either operator-selected evidence or trusted root state;
        # privileged consumers validate identities and reconstruct owned paths.
        return decode_json(Path(path).read_text(encoding="utf-8"))  # NOSONAR S8707: no agentic entry point.
    except (OSError, ValueError) as exc:
        raise BenchError(f"Cannot read {path}: {exc}") from exc


def append_event(path, event):
    path = Path(path)
    existed = path.exists()
    record = {"monotonic_ns": time.monotonic_ns(), "wall_time": datetime.now(UTC).isoformat(), **event}
    with path.open("a", encoding="utf-8") as stream:  # NOSONAR S8707: local operator archive or reconstructed root-owned journal, no agent/server.
        stream.write(json.dumps(record, allow_nan=False, sort_keys=True) + "\n")
        stream.flush()
        os.fsync(stream.fileno())
    if not existed:
        directory = os.open(path.parent, os.O_RDONLY | os.O_DIRECTORY)
        try:
            os.fsync(directory)
        finally:
            os.close(directory)
