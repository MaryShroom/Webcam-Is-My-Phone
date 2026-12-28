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
