# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Disposable directories that can contain a private portal's FUSE mount."""
from contextlib import contextmanager
import errno
import os
from pathlib import Path
import shutil
import stat
import tempfile
import time
import traceback

from vela_bench.host import _mount_targets


class CleanupError(RuntimeError):
    """A private session was not fully released. Stop before the next block."""


def _remove_private_tree(root, original, *, timeout=8):
    # Check mountinfo before touching a disconnected runtime/doc. stat and
    # ismount can themselves fail with ENOTCONN and miss same-FS bind mounts.
    deadline = time.monotonic() + timeout
    while True:
        mounts = _mount_targets()
        if Path('/') not in mounts:
            raise RuntimeError(f'Cannot verify private mounts, retained {root}')
        blocked = next((path for path in mounts if path.is_relative_to(root)), None)
        if blocked is None:
            try:
                current = root.lstat()
                if (not stat.S_ISDIR(current.st_mode) or not os.path.samestat(original, current)
                        or not shutil.rmtree.avoids_symlink_attacks):
                    raise RuntimeError(f'Unsafe private directory cleanup, retained {root}')
                # The fd-based implementation unlinks nested symlinks without
                # following them. It does not change file or directory modes.
                shutil.rmtree(root)
                return
            except OSError as exc:
                # The portal can still be releasing the mount during readdir.
                if exc.errno not in (errno.ENOTCONN, errno.EBUSY):
                    raise
                blocked = exc.filename or root
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise RuntimeError(f'Private mount still busy at {blocked}, retained {root}')
        time.sleep(min(.1, remaining))


@contextmanager
def private_directory(*, prefix, controller=False):
    # TemporaryDirectory installs an unconditional finalizer, which could
    # retry removal through a live mount after the bounded wait failed.
    root = Path(tempfile.mkdtemp(prefix=prefix))
    root = root.parent.resolve(strict=True) / root.name
    original = root.lstat()
    if not stat.S_ISDIR(original.st_mode):
        raise CleanupError(f'Unsafe private directory: {root}')
    try:
        yield str(root)
    finally:
        try:
            _remove_private_tree(root, original)
        except (OSError, RuntimeError) as error:
            if controller:
                # Preserve both the original case failure and the cleanup
                # traceback across the private D-Bus and user-scope wrappers.
                traceback.print_exc()
                raise SystemExit(os.EX_IOERR) from error
            raise CleanupError(f'Private runtime cleanup failed for {root}: {error}') from error
