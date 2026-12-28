# WIMP — Webcam Is My Phone

Low-latency Android-to-Linux H.264 webcam streaming over ADB with hardware-accelerated decoding (`VA-API` / `CUDA`), `v4l2loopback` virtual camera output, a zero-copy SHM preview + control GUI (`wimp-gui`), and an on-demand `systemd --user` unit that unloads `v4l2loopback` when idle.

---

## Project Layout

```text
.
├── android/          # Kotlin camera sender (CameraStreamer, CamForegroundService, MainActivity)
├── common/           # Shared Annex-B parser, AU ring buffer, protocol, ingest loop
├── daemon/           # C++20 daemon (decode, transform, pacer, V4L2 sink, SHM preview, control server)
├── gui/              # SDL2 + Dear ImGui preview & control client
├── scripts/          # wimp-v4l2-helper and wimp.service.example
├── tools/            # mock.cpp test sender
├── CMakeLists.txt
└── TODO.md
```

---

## 1. Build Host Daemon & GUI

```fish
cmake -S . -B build -G Ninja -DWIMP_BUILD_GUI=ON
cmake --build build --target wimp wimp-gui -j
```

Binaries generated:
- `build/daemon/wimp` — host daemon (ingest, decode, transform, pacer, V4L2 sink, SHM preview, UNIX control socket)
- `build/gui/wimp-gui` — SDL2 + Dear ImGui preview and control window

To build only the daemon (without GUI):
```fish
cmake -S . -B build -G Ninja -DWIMP_BUILD_GUI=OFF
cmake --build build --target wimp -j
```

---

## 2. Install Virtual Camera Helper, `sudoers`, and `systemd --user` Unit

The helper script lives at `/usr/local/bin/wimp-v4l2-helper` (owned by `root:root`, mode `0755`) so the unprivileged `systemd --user` unit can load and unload `v4l2loopback` on demand without leaving the module loaded when idle.

### Install binaries & unit
```fish
sudo install -o root -g root -m 0755 scripts/wimp-v4l2-helper /usr/local/bin/wimp-v4l2-helper
bash -n /usr/local/bin/wimp-v4l2-helper

install -Dm755 build/daemon/wimp ~/.local/bin/wimp
install -Dm644 scripts/wimp.service.example ~/.config/systemd/user/wimp.service
```

### Add narrow `NOPASSWD` sudoers rule
```fish
sudo visudo -f /etc/sudoers.d/wimp-v4l2
```

Add (replace `USER` with your username if different):
```text
USER ALL=(root) NOPASSWD: /usr/local/bin/wimp-v4l2-helper up
USER ALL=(root) NOPASSWD: /usr/local/bin/wimp-v4l2-helper down
```

Lock down permissions and validate:
```fish
sudo chmod 0440 /etc/sudoers.d/wimp-v4l2
sudo visudo -cf /etc/sudoers.d/wimp-v4l2
```

### Reload systemd
```fish
systemctl --user daemon-reload
```

*(Leave `wimp.service` disabled if you want zero `v4l2loopback` module loaded at boot/idle.)*

---

## 3. Android Build & Launch

```fish
set -l serial XXXXXXXXXXXXXXX
cd android
gradle assembleDebug
```

Generated APK: `app/build/outputs/apk/debug/app-debug.apk`

Install, grant camera permission, launch, and verify the abstract UNIX socket (`mycam`):
```fish
set -l serial XXXXXXXXXXXXXXX
set -l apk app/build/outputs/apk/debug/app-debug.apk

adb -s $serial forward --remove-all
adb -s $serial install -r "$apk"
adb -s $serial shell am force-stop com.wimp.service
adb -s $serial shell pm grant com.wimp.service android.permission.CAMERA
adb -s $serial shell am start -n com.wimp.service/.MainActivity
sleep 1
adb -s $serial shell 'grep -i mycam /proc/net/unix || true'
```

Start the foreground service directly (optional):
```fish
set -l serial XXXXXXXXXXXXXXX
adb -s $serial shell am start-foreground-service -n com.wimp.service/.CamForegroundService
adb -s $serial shell pidof com.wimp.service
```

---

## 4. Running WIMP

### Option A: Via `systemd --user` (Recommended)
Loads `/dev/video10` (`WimpCam`, `exclusive_caps=1`) on start and unloads `v4l2loopback` on stop:
```fish
systemctl --user start wimp.service
systemctl --user status wimp.service --no-pager
```

Launch the preview/control GUI in another terminal:
```fish
./build/gui/wimp-gui
```

Stop the daemon and unload `v4l2loopback`:
```fish
systemctl --user stop wimp.service
lsmod | grep v4l2loopback   # should output nothing when no app holds /dev/video10
```

### Option B: Manual CLI
```fish
# Manual forward first:
adb -s XXXXXXXXXXXXXXX forward tcp:5555 localabstract:mycam
./build/daemon/wimp --port 5555

# Or auto-rearm adb forward on USB add/remove events:
./build/daemon/wimp --adb-forward --serial XXXXXXXXXXXXXXX --port 5555
```

---

## 5. Control Socket & Troubleshooting

The daemon exposes a newline-delimited ASCII UNIX socket at `/run/user/$UID/wimp.sock` and a seqlock-synchronized preview buffer at `/dev/shm/wimp_preview`.

### Check status
```fish
printf "GET_STATUS\n" | socat -t 1 - UNIX-CONNECT:/run/user/(id -u)/wimp.sock
```

### View logs
```fish
journalctl --user -xeu wimp.service -n 30 --no-pager
```

### If `v4l2loopback` stays loaded after stopping
```fish
fuser -v /dev/video10
```
Close the app holding `/dev/video10` (e.g., OBS, browser), then run:
```fish
sudo -n /usr/local/bin/wimp-v4l2-helper down
```
