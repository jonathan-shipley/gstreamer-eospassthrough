# eospassthrough — GStreamer Compositor Bin with EOS Propagation
## Overview

eospassthrough is a custom GStreamer plugin that wraps a compositor inside a GstBin, adding intelligent end-of-stream (EOS) handling.

When one of the compositor’s input sources emits an EOS, this bin forwards EOS events to all other input pads, allowing the compositor to gracefully shut down the pipeline.

This is particularly useful for cases where one source (e.g. a frozen image overlay) never ends on its own — such as when displaying a permanent logo over a video.
Normally, the compositor keeps running because the image stream never reaches EOS.
eospassthrough solves that by ensuring the pipeline terminates when the primary video stream ends.

## Features

Transparent wrapper around compositor

Adds a property primary-pad-index to specify which input pad controls EOS propagation

Automatically creates ghost pads for compositor sink pads

Forwards EOS from the primary pad to all other sinks

Enables clean pipeline teardown when the primary source ends

## Build Instructions
`meson setup build`
`meson compile -C build`


Optionally, you can install it system-wide:

`sudo meson install -C build`


If testing locally without installation:

`export GST_PLUGIN_PATH="$(pwd)/build"`

Testing the Plugin

Use this GStreamer pipeline to test EOS propagation:

```
``` sh
gst-launch-1.0 -v \
  eospassthrough name=mix primary-pad-index=0 ! videoconvert ! autovideosink \
  videotestsrc pattern=ball num-buffers=150 ! video/x-raw,framerate=30/1 ! queue ! mix.sink_0 \
  filesrc location=overlay.png ! pngdec ! imagefreeze ! video/x-raw,framerate=30/1 ! queue ! mix.sink_1

```


The videotestsrc produces 150 frames, then ends.
The imagefreeze element never ends on its own.
When the test video reaches EOS, the plugin injects EOS into all other sink pads.
The compositor and entire pipeline then terminate normally.

## Example Use Case
Imagine a logo or static overlay (frozen image) composited over a video.
Without eospassthrough, the pipeline would hang after the video ends because the overlay never emits EOS.
With eospassthrough, the pipeline ends cleanly as soon as the video finishes.

## License

Licensed under the LGPL v2.1 (same as GStreamer).
