# The sigrok decoders on Android

CPython 3.15 runs inside the application and the decoders of `decoders/` (unmodified, from Lizard-Logic) run in it, one thread for each stack.

- `fetch.py` (run once, and again after changing `srd.py` or a decoder): gets CPython for Android into `dist/`, copies `libpython3.15.so` to
  `jniLibs` and makes `assets/python/python.zip` (`lib/python3.15`, `code/srd.py`, `decoders/`) and `version.txt`, its hash.
- The application unpacks the zip in its files folder and calls `pythonStart` once.
- `srd.py`: what `weblogic/srd.py` and the decoder process of `weblogic/decode.py` did, without numpy.
- `../core/srd_module.cpp`: the module `_srd`: `wait()` (`engine.cpp`, which knows nothing of Python) and the sink that fills a `DecodeStore`.
- `../core/python_host.cpp`: starts the interpreter and the threads. `DecodeRun`'s destructor also ends a decoder that is busy in Python.
- On the PC the tests build `_srd.abi3.so` in `build/host` and use `srd.py` as it is (`../tests/conformance.py`, `../tests/engine_check.py`).

Known differences in `conformance.py`: those of Lizard-Logic (`ir_irmp`, `avr_isp`, `graycode`, `timing`, `spdif`: see its `docs/conformance.md`) and `z80`, whose
captures have 34 channels: the engine, like the files that can be opened, reaches 32.
