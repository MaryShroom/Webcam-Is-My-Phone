# WIMP — Webcam Is My Phone — USB Android 13 to Linux C++ Webcam TODO

Architecture: Android 13 Foreground Service (`LocalServerSocket("mycam")`, no `INTERNET`) -> `adb forward` -> C++20 daemon (FFmpeg/HW decode + V4L2 sink) + SDL2/Dear ImGui GUI, with on-demand `v4l2loopback` or custom V4L2 `vb2` kernel module.

## Phase 0: Environment & Toolchain (CachyOS dev + Ubuntu 24.04 test)
- [x] Install host build/runtime deps on CachyOS (and runtime/test deps as needed on Ubuntu 24.04).
- [x] Install Android CLI toolchain on CachyOS (JDK, cmdline-tools, platform-tools, android-33, NDK 28.2).
- [x] Verify `ANDROID_HOME` & `adb` on CachyOS; verify `adb`, kernel headers, and DKMS/V4L2 readiness on Ubuntu 24.04 before test runs.
- [x] Create repo layout: `/daemon`, `/gui`, `/android`, `/kmod` (optional), `/scripts`, `TODO.md`.

## Phase 1: USB Handshake & Framing Protocol
- [x] Define shared binary header (`magic`, `msg_type`, `flags`, `pts_us`, `payload_len`) for `HELLO`, `ACK`, `SPS_PPS`, `IDR`, `P_FRAME`, `CTRL`, `PING/PONG`.
- [ ] Implement Android `LocalServerSocket("mycam")` accept loop inside a Foreground Service + `PARTIAL_WAKE_LOCK`.
- [x] Run the PC <-> Android handshake test over `adb forward tcp:5555 localabstract:mycam` and verify clean disconnect/reconnect.
- [ ] Add `libudev` / `adb` reconnect watcher on Linux so random Android reboots do not crash the daemon.

## Phase 2: Android Camera2 + MediaCodec Annex-B Streamer
- [ ] Configure `Camera2` capture session -> `MediaCodec` (`video/avc`, `KEY_LOW_LATENCY = 1`, CBR, short I-frame interval).
- [ ] Prepend SPS/PPS on stream start and on format changes; tag keyframes (`IDR`) and timestamps.
- [ ] Add bidirectional control parser on the socket (`EXPOSURE`, `ISO`, `AF_LOCK`, `TORCH`, `ZOOM`, `BITRATE`, `CAM_SWITCH`).
- [ ] Test raw H.264 dump on Linux (`adb forward ... | ffmpeg -i - ...` or custom reader) in Airplane Mode.

## Phase 3: Virtual Camera Driver / Sink Layer
- [ ] **Option A (On-demand `v4l2loopback`):**
  - [ ] Write a small privileged helper or `systemd-run` / `polkit` wrapper for `modprobe v4l2loopback exclusive_caps=1 video_nr=10 card_label="PhoneCam"`.
  - [ ] Handle `modprobe -r` teardown safely when `/dev/video10` is busy (close writer fd, report status, skip unload if held).
- [ ] **Option B (Custom V4L2 kernel module):**
  - [ ] Implement minimal `videobuf2` capture node + control/ring-buffer interface.
  - [ ] Add DKMS `Makefile` compatible with CachyOS rolling kernels and Ubuntu 24.04 kernels (and MOK signing notes for Secure Boot).
- [ ] Validate `/dev/video10` with `v4l2-ctl --all` and test capture in Chromium/OBS/PipeWire.

## Phase 4: C++20 Daemon (Decode, Rotate, Pacing, Sink)
- [ ] Implement socket ingest + ring buffer with drop-to-latest-IDR recovery on stall.
- [ ] Decode Annex-B H.264 via `libavcodec` (NVDEC/CUDA or VA-API primary, software `h264` fallback).
- [ ] Convert colorspace (`NV12`/`YUYV`) and apply 90/180/270 rotation + mirror without renegotiating V4L2 caps mid-stream.
- [ ] Emit a static "Reconnecting / Offline" frame when ADB drops so downstream apps stay alive.
- [ ] Expose local UNIX control socket + shared memory (`shm_open`) preview buffer for the GUI.

## Phase 5: GUI & Packaging
- [ ] Build SDL2 + Dear ImGui preview/control window (live texture, FPS/latency readout, reconnect button, camera controls).
- [ ] Add optional systemd user unit for daemon lifecycle (without leaving virtual camera modules loaded when idle).
- [ ] Stress-test thermal/battery behavior (cap to 720p30/1080p30, screen off, verify multi-hour stability).
