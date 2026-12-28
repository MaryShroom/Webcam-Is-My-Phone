WIMP — Webcam Is My Phone

``` bash
cmake -S . -B build -G Ninja
cmake --build build
./build/daemon/wimp
``` 

``` bash
# Manual forward mode:
./build/daemon/wimp --port 5555

# Or let it re-arm adb forward on USB add/remove events:
./build/daemon/wimp --adb-forward --serial XXXXXXXXXXXXXXX --port 5555
```

# Android Build

``` bash
set -l serial XXXXXXXXXXXXXXX
cd android
gradle assembleDebug
``` 

Generated APK location `app/build/outputs/apk/debug/app-debug.apk`

``` bash
set -l serial XXXXXXXXXXXXXXX
set -l apk app/build/outputs/apk/debug/app-debug.apk
adb -s $serial forward --remove-all
adb -s $serial install -r "$apk"
adb -s $serial shell am force-stop com.wimp.service
adb -s $serial shell pm grant com.wimp.service android.permission.CAMERA
adb -s $serial shell am start -n com.wimp.service/.MainActivity
sleep 1
adb -s $serial shell 'grep -i mycam /proc/net/unix || true'
adb -s $serial forward tcp:5555 localabstract:mycam
``` 

``` bash
set -l serial XXXXXXXXXXXXXXX
adb -s $serial shell am start-foreground-service -n com.wimp.service/.CamForegroundService
adb -s $serial shell pidof com.wimp.service
``` 

# Setup Camera

Copy `scripts/wimp-v4l2-helper` into `/usr/local/libexec/wimp-v4l2-helper`,owned by root:root, mode 0755.

``` bash
sudo cp ./scripts/wimp-v4l2-helper /usr/local/libexec/wimp-v4l2-helper
sudo chown root:root /usr/local/libexec/wimp-v4l2-helper
sudo chmod 0755 /usr/local/libexec/wimp-v4l2-helper
bash -n /usr/local/libexec/wimp-v4l2-helper
``` 

``` bash
sudo install -d -m 0755 /usr/local/libexec
sudo install -o root -g root -m 0755 ./scripts/wimp-v4l2-helper /usr/local/libexec/wimp-v4l2-helper
``` 
