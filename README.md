# Lizard Logic

Native logic analyzer for Android with the **8-channel Saleae Logic** (the original one, USB `0925:3881`) and the many compatible analyzers with a Cypress FX2 chip,
based on [Lizard Logic for the web](https://github.com/4m1g0/Lizard-Logic). Kotlin and Compose for the interface, C++ for the USB, the samples and the analysis, and the 131 protocol decoders of
[sigrok](https://sigrok.org), unmodified, in an embedded CPython.

![A command to a SPI flash: decoded under the signals, and found in the table](docs/img/spi-flash.png)

## Status

| Part | State |
|---|---|
| Samples and zoom, triggers, files, detection, comparison, decoder engine | Compared with the Python original on the PC (`native/tests`) |
| Demo signals: capture, decoders, detection, saving `.sr` | Tried on a Xiaomi 13T Pro (Android 16) |
| Interface: gestures, cursors, panels, triggers, comparison, menus | Screen tests pass on the same phone, with the demo signals |
| FX2 analyzer | **Tested only against an imitation of the USB library** (`native/tests/fx2_test.cpp`), never with a real one |

Not included from the web version: the MCP server for assistants. `ir_irmp` does not work (it needs a native library that is not included).
The Saleae Logic 4, Logic 8, Logic Pro 8 and Pro 16 have a closed protocol and do not work.

The analyzer has no firmware of its own: the application loads it, the analyzer disconnects and comes back as a new device, and Android may ask for the permission twice.

## First steps

An empty tab shows three steps (connect, capture, understand) and **Try with an example**, which captures from the demo signals. After a capture without decoders a bar
offers to find out what the signals are; **Add** on a result adds its decoder and shows the decoded data. The **?** button keeps the steps, a short glossary and the gestures.
From the empty screen to decoded text: three taps (example, find out, add).

## Build

Needs JDK 21, and the Android SDK with `platforms;android-37.2`, `build-tools;37.0.0`, `ndk;29.0.14206865` and `cmake;4.1.2`.

```bash
python3 native/python/fetch.py            # once, and after changing srd.py or a decoder: CPython for Android and the assets
export JAVA_HOME=~/Android/jdk            # local.properties: sdk.dir=<path of the SDK>
./gradlew :app:assembleDebug              # app/build/outputs/apk/debug/app-debug.apk
```

Debug builds can be driven from adb: see `app/src/debug/java/org/lizardapps/logic/DebugReceiver.kt`.

## Tests, on the PC

With the Python of Lizard Logic for the web (`PY=../Lizard-Logic/.venv/bin/python`):

```bash
for t in capture trigger demo files store detect; do $PY native/tests/compare_$t.py; done
$PY native/tests/engine_check.py          # the engine of the decoders, step by step
# fx2_test.cpp: the command is in its first lines
# sigrok's own tests; clone sigrok-test and sigrok-dumps in one folder; the tests unpack gigabytes: set TMPDIR to a disk if /tmp is in memory
python3 native/tests/conformance.py FOLDER --mb=0-150 --jobs=5
python3 native/tests/conformance.py FOLDER --mb=150-1000000 --jobs=1      # captures of up to gigabytes: one at a time
$PY native/tests/compare_detect.py FOLDER/sigrok-dumps 0/3                # and 1/3, 2/3
```

## Screen tests, on the phone

They work with the demo signals, in tabs of their own that they close at the end. Install both APKs with `adb install -r`, not with `connectedAndroidTest`,
which uninstalls the application at the end, with its data. On Xiaomi phones the installation is accepted on the screen.

```bash
./gradlew :app:assembleDebug :app:assembleDebugAndroidTest
adb install -r app/build/outputs/apk/debug/app-debug.apk
adb install -r -t app/build/outputs/apk/androidTest/debug/app-debug-androidTest.apk
adb shell am instrument -w org.lizardapps.logic.test/androidx.test.runner.AndroidJUnitRunner
adb exec-out run-as org.lizardapps.logic tar -C files -cf - test | tar -xf -      # a picture of each step, in test/
```

`GuideTest` goes the same way as a beginner (upright and lying down) and leaves its pictures in `files/screens`.

## Structure

```
native/core/           plain C++17, also built on the PC: capture, triggers, FX2, files, detection, comparison, decoder engine
native/python/         srd.py (what the decoders see), the decoders, and fetch.py
native/tests/          tests, most of them comparisons with the web version
native/third_party/    libusb, miniz and the fx2lafw firmware
app/src/main/cpp/      JNI
app/src/main/java/     Lab (owner of the tabs), Analyzer (USB), CaptureService, ui/
```

Analyzer -> USB thread -> storing thread -> file mapped in memory, which the screen and the decoders read while it grows. All the decoders share one Python
interpreter, so several at once take turns. Decoders of your own go in the folder that Settings shows.

## Licence

GPL-3.0-or-later (see `LICENSE`), like the web version. The licences of the libraries are in `native/third_party/README.md`.
