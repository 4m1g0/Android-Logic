package org.androidlogic.app

/**
 * The C++ core (see `cpp/jni.cpp`). `ByteArray` results are JSON in UTF-8. Handles are never 0, except where it is said, and have to be freed once.
 * Nothing here may be called from the main thread, except [status], [columns], [edges] and [decodeView], which are fast.
 */
object Native {
    init { System.loadLibrary("androidlogic") }

    // ---- captures
    /** 0 = the folder cannot be made. */
    external fun captureCreate(folder: String): Long
    /** One that finished earlier; 0 = there is none. */
    external fun captureOpen(folder: String): Long
    external fun captureFree(cap: Long)
    /** out: count, state (0 starting, 1 waiting for the trigger, 2 running, 3 done, 4 failed), trigger (-1 none), bytes per sample, rate, seen while waiting. Also extends the pyramid. */
    external fun status(cap: Long, out: LongArray)
    external fun message(cap: Long): ByteArray
    external fun captureStop(cap: Long)
    /** AND and OR of n columns of 2^k samples from column [first]; returns how many there are. */
    external fun columns(cap: Long, k: Int, first: Long, n: Int, and: IntArray, or: IntArray): Int
    /** out: edge before the previous, previous, next, after the next (-1 none). Returns the level at [sample], -1 if it is outside. */
    external fun edges(cap: Long, channel: Int, sample: Long, out: LongArray): Int
    /** [{rising, falling, freq, duty}...] */
    external fun stats(cap: Long, a: Long, b: Long, channels: Int): ByteArray

    // ---- devices. spec: {"rate", "limit" (0 = until stopped), "pre" (0..1), "trigger": {...}|null}
    /** Blocks until the capture is over, and finishes it. The errors are left in the capture. */
    external fun runDemo(cap: Long, spec: String)
    /** Is the firmware in the analyzer? 1 yes, 0 no, -1 it does not answer. */
    external fun fx2Ready(fd: Int): Int
    /** "" = loaded: it is going to disconnect and come back. */
    external fun fx2Load(fd: Int, firmware: ByteArray): String
    /** As [runDemo]. */
    external fun runFx2(cap: Long, fd: Int, spec: String)
    /** {"trigger": the valid spec, "text": what it waits for} or {"error"}. names: JSON array */
    external fun checkTrigger(trigger: String, names: String, rate: Long): ByteArray

    // ---- files
    /** Into a new capture. {"names", "used", "setup"} or {"error"} */
    external fun loadFile(cap: Long, path: String, name: String, options: String): ByteArray
    /** spec: {"format", "channels": [[bit, name]...], "a", "b", "setup", "every"}. "" = good. */
    external fun saveFile(cap: Long, path: String, spec: String): String

    // ---- analysis
    /** b = -1: to the end */
    external fun detect(cap: Long, names: String, channels: IntArray, a: Long, b: Long): ByteArray
    /** spec: {"align", "channels", "names", "rows": ["0.1"...]|null, "skip": [[decoder, class]...]}; decodeA, decodeB: 0 = without messages. {"zero", signals of compare.signals, "decoded"} */
    external fun compare(a: Long, b: Long, spec: String, decodeA: Long, decodeB: Long): ByteArray

    // ---- decoders
    /** Once. "" = good. */
    external fun pythonStart(home: String, code: String, decoders: String): String
    /** {"decoders": [...], "broken": {}} */
    external fun catalogue(): ByteArray
    external fun decodeStart(cap: Long, stack: String): Long
    /** Stops it and frees it. */
    external fun decodeFree(run: Long)
    external fun decodeStatus(run: Long): ByteArray
    external fun decodeView(run: Long, a: Double, b: Double, samplesPerPixel: Double): ByteArray
    /** query: {"rows": ["0.1"...]|null, "text", "from", "to", "skip"}; at >= 0: around that sample. {"total", "offset", "items": [[start, end, decoder, row, class, text]...], "at"} */
    external fun decodeTable(run: Long, query: String, offset: Long, limit: Int, at: Double): ByteArray
    external fun decodeCsv(run: Long, path: String, query: String, info: String, rate: Double): Boolean
    /** out: total, sample of the first byte */
    external fun decodeBytes(run: Long, decoder: Int, cls: Int, offset: Long, limit: Int, out: LongArray): ByteArray
}
