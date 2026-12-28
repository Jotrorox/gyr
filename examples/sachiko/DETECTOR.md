# Optional death detection

The Sachiko example can count death screens using an existing model trained
for a game's Twitch category. Only enable detection with trusted local models
and an input you are permitted to analyze. No trained weights, videos or
credentials are included.

## Setup

On macOS or Linux, install FFmpeg on the executable search path. Use Python
3.12 and a dedicated environment for [the inference worker](src/detector/infer.py).
These versions were used for local inference. Streamlink is only required
for the live watcher.

```sh
python3.12 -m venv "$HOME/.venvs/sachiko"
. "$HOME/.venvs/sachiko/bin/activate"
python -m pip install numpy==2.5.5 onnxruntime==1.32.0
python -m pip install 'streamlink>=7,<9'
```

From the repository root, build the bot and point it at the **parent**
directory of the numeric game folders. For a service, put the environment's
`bin` on its `PATH` and set `SACHIKO_INFERENCE_HELPER` to an absolute path
in the process environment. The default helper path is relative to the
repository root.

```sh
build/gyr build examples/sachiko -o build/sachiko
export SACHIKO_INFERENCE_HELPER="$PWD/examples/sachiko/src/detector/infer.py"
export DEATH_MODELS_DIR=/absolute/path/to/models
build/sachiko test-video 488632 /absolute/path/to/recording.mp4
```

The example above reads `488632/model.onnx` and `488632/model.json` in
`DEATH_MODELS_DIR`. The latter contains the settings used during training.

```json
{
  "input_size": 224,
  "crop": [0.15, 0.05, 0.7, 0.55],
  "threshold": 0.8,
  "min_frames": 2,
  "cooldown_secs": 20
}
```

`input_size` is required and must be 16 through 1024. The crop is
`[left, top, width, height]` in fractions of the source frame, defaulting
to the whole image. The other fields default to the values shown. The
metadata file may contain up to 8192 bytes and 128 JSON nodes.

## How it works

The same pipeline runs on files and live video. FFmpeg samples two frames
per second, crops them, scales them to the square input size and produces
RGB24. The worker converts RGB into a contiguous float32 tensor with shape
`[1, 3, input_size, input_size]` in the range 0 to 1. The model must perform
any additional normalization itself and return the death probability as the
first element of its first output. The Python process sends just the
probabilities to Gyr.

Gyr requires `min_frames` consecutive samples at or above the threshold.
Another death requires both four consecutive clear samples and the full
cooldown. File playback uses frame time. Live detection uses a monotonic
clock. A stalled worker times out after 90 seconds without a complete
sample. Cancelling the watcher terminates its process group.

`test-video` reports detections locally without connecting to Twitch,
posting messages or touching the bot database. An optional
`recording.mp4.deaths.json` beside the recording enables comparison with
manually marked deaths.

```json
{"deaths":[{"start":15.5,"end":19.0},{"start":48.5}]}
```

A mark matches from one second before its start through five seconds after
its end. An omitted end defaults to four seconds after the start. The
comparison accepts up to 512 marks, 128 KiB and 4096 JSON nodes.

Live detection is off by default. For `--live`, set `DEATH_MODELS_DIR` in
the environment or bot configuration and install a model for each category
to watch. Categories without a model are skipped. The watcher runs Streamlink and FFmpeg in a
supervised group and processes the stream through pipes without saving a
recording. Each detection invokes the bot's stream-specific counter and
announcement handler.
