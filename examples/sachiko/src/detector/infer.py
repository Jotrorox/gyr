"""Private, isolated process for Sachiko. Write one little-endian double per frame."""

import contextlib
import os
import signal
import struct
import subprocess as sp
import sys
import threading
import time
from pathlib import Path


def monitor_parent(parent):
    # The Gyr owner puts us in a new group. Also stop the video tools if the
    # bot itself is terminated without getting to run cancellation glue.
    while os.getppid() == parent:
        time.sleep(1)
    if os.getpgrp() == os.getpid():
        os.killpg(os.getpid(), signal.SIGKILL)


@contextlib.contextmanager
def pipe(args, stdin=sp.DEVNULL):
    with sp.Popen(args, stdin=stdin, stdout=sp.PIPE) as child:
        try:
            yield child.stdout
            if child.wait(timeout=10) != 0:
                raise RuntimeError(f"{args[0]} exited with status {child.returncode}")
        finally:
            if child.poll() is None:
                child.kill()
                child.wait()


def run(model, mode, source, size, x, y, w, h):
    import numpy as np
    import onnxruntime as rt

    options = rt.SessionOptions()
    options.intra_op_num_threads = 1
    options.inter_op_num_threads = 1
    session = rt.InferenceSession(model, options, providers=["CPUExecutionProvider"])
    image, = session.get_inputs()
    size = int(size)
    shape = (1, 3, size, size)
    if image.type != "tensor(float)" or len(image.shape) != 4 or any(
        isinstance(dim, int) and dim != expected
        for dim, expected in zip(image.shape, shape)
    ):
        raise ValueError(f"expected a float32 image of shape {shape}")
    filt = f"fps=2,crop=iw*{w}:ih*{h}:iw*{x}:ih*{y},scale={size}:{size}"
    with contextlib.ExitStack() as stack:
        stdin = sp.DEVNULL
        if mode == "live":
            stdin = stack.enter_context(pipe([
                "streamlink", "--no-config", "--stdout", "--loglevel", "error",
                f"https://twitch.tv/{source}", "480p,480p30,360p,360p30,best",
            ]))
            source = "pipe:0"
        else:
            source = str(Path(source).resolve(strict=True))
        frames = stack.enter_context(pipe([
            "ffmpeg", "-nostdin", "-loglevel", "error", "-protocol_whitelist", "file,pipe",
            "-i", source, "-an", "-vf", filt, "-f", "rawvideo", "-pix_fmt", "rgb24", "pipe:1",
        ], stdin))
        if mode == "live":
            stdin.close()
        count = size * size * 3
        while raw := frames.read(count):
            if len(raw) != count:
                raise ValueError("truncated RGB frame")
            # The trained model already includes normalization and softmax.
            rgb = np.frombuffer(raw, np.uint8).reshape(size, size, 3)
            pixels = np.ascontiguousarray(rgb.transpose(2, 0, 1), dtype=np.float32)
            pixels /= np.float32(255)
            prediction = session.run(None, {image.name: pixels.reshape(shape)})[0]
            probability = float(prediction.flat[0])
            if not 0 <= probability <= 1:
                raise ValueError("invalid probability")
            sys.stdout.buffer.write(struct.pack("<d", probability))
            sys.stdout.buffer.flush()


if __name__ == "__main__":
    parent = int(os.environ.pop("SACHIKO_PARENT_PID", os.getppid()))
    threading.Thread(target=monitor_parent, args=(parent,), daemon=True).start()
    try:
        run(*sys.argv[1:])
    except Exception as error:
        print(f"Death detector failed: {error}", file=sys.stderr)
        sys.exit(1)
