package org.lizardapps.logic

import android.graphics.Bitmap
import androidx.annotation.StringRes
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.test.click
import androidx.compose.ui.test.doubleClick
import androidx.compose.ui.test.hasClickAction
import androidx.compose.ui.test.hasContentDescription
import androidx.compose.ui.test.hasTestTag
import androidx.compose.ui.test.hasText
import androidx.compose.ui.test.junit4.v2.createAndroidComposeRule
import androidx.compose.ui.test.onAllNodesWithTag
import androidx.compose.ui.test.onChildren
import androidx.compose.ui.test.onFirst
import androidx.compose.ui.test.onLast
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performTextInput
import androidx.compose.ui.test.performTouchInput
import androidx.compose.ui.test.pinch
import androidx.compose.ui.test.swipeLeft
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import java.io.File

/**
 * Goes through the screens with the demo signals, in a tab of its own that is closed at the end. Run it with `am instrument` (README).
 * Leaves pictures in the folder files/test of the application.
 */
class ScreensTest {
    @get:Rule val ui = createAndroidComposeRule<MainActivity>()
    private lateinit var before: Set<String>
    private val tab get() = Lab.state.value.tab!!

    private fun text(@StringRes id: Int, vararg a: Any) = ui.activity.getString(id, *a)
    private fun click(t: String) = ui.onAllNodes(hasText(t) and hasClickAction()).onFirst().performClick()
    private fun wait(what: () -> Boolean) = ui.waitUntil(20_000, what)
    /** A tap on the tab that is open folds the panel; the first one is open at the start. */
    private var panel = "decoders"
    private fun panel(name: String) {
        if (name != panel) ui.onNodeWithTag("tab_$name").performClick()
        panel = name
    }
    private fun shows(t: String) = ui.onAllNodes(hasText(t, substring = true)).fetchSemanticsNodes(false).isNotEmpty()

    private fun picture(name: String) {
        ui.waitForIdle()
        Thread.sleep(500)                                            // the signals are drawn with what another thread brings
        val b = InstrumentationRegistry.getInstrumentation().uiAutomation.takeScreenshot() ?: return
        val small = Bitmap.createScaledBitmap(b.copy(Bitmap.Config.ARGB_8888, false), b.width / 2, b.height / 2, true)
        File(ui.activity.filesDir, "test").apply { mkdirs() }.resolve("$name.png").outputStream().use { small.compress(Bitmap.CompressFormat.PNG, 100, it) }
    }

    @Before fun demo() {
        wait { Lab.state.value.python == PythonState.READY && Lab.state.value.tabs.isNotEmpty() }
        before = Lab.state.value.tabs.map { it.id }.toSet()
        Lab.newTab()
        wait { tab.id !in before }
        Lab.setSetup { Setup(device = Device.DEMO, rate = 4_000_000, limit = 4_000_000) }
        wait { tab.setup.device == Device.DEMO }
    }

    @After fun close() {
        Lab.stop()
        wait { Lab.state.value.tabs.none { it.running } }
        Lab.state.value.tabs.filter { it.id !in before }.forEach { Lab.closeTab(it.id) }
        wait { Lab.state.value.tabs.all { it.id in before } }
    }

    private fun capture() {
        val old = tab.cap?.handle
        ui.onNodeWithTag("run").performClick()
        wait { tab.cap != null && tab.cap?.handle != old && tab.cap?.state == CapState.DONE && !tab.running }
    }

    @Test fun detectsAndDecodes() {
        capture()
        assertEquals(4_000_000L, tab.cap!!.count)
        panel("decoders")
        ui.onNodeWithTag("detect").performClick()
        wait { shows("115200") }
        picture("detect")
        click(text(R.string.decoders_add_all, 4))
        wait { tab.decoders.size == 4 && tab.decoders.all { it.status.done } }
        assertTrue(tab.decoders.all { it.status.error.isEmpty() && it.status.counts.values.sum() > 0 })
        if (shows(text(R.string.decoders_close))) click(text(R.string.decoders_close))
        picture("decoders")

        panel("table")
        picture("table")
        ui.onNodeWithTag("table_list").onChildren().onFirst().performClick()
        picture("table_go")
        ui.onNodeWithTag("table_search").performTextInput("start bit")     // it looks in each item, and in UART each letter is one
        wait { ui.onAllNodes(hasText(text(R.string.panels_items, "320"))).fetchSemanticsNodes(false).isNotEmpty() }      // one for each byte
        picture("table_search")
        panel("bytes")
        picture("bytes")
    }

    /** The two pictures of the README: a read of a SPI flash, in the signals and in the table. */
    @Test fun picturesOfTheReadme() {
        Lab.putDecoder(DecoderSetup("readme", listOf(Layer("spi", channels = mapOf("cs" to 3, "clk" to 4, "mosi" to 5, "miso" to 6)), Layer("spiflash"))))
        capture()
        wait { tab.decoders.size == 1 && tab.decoders[0].status.done }
        panel("table")
        ui.onNodeWithTag("table_search").performTextInput("read data")
        InstrumentationRegistry.getInstrumentation().uiAutomation.performGlobalAction(android.accessibilityservice.AccessibilityService.GLOBAL_ACTION_BACK)      // the keyboard
        wait { ui.onAllNodes(hasText("Read data (", substring = true) and hasClickAction()).fetchSemanticsNodes(false).isNotEmpty() }
        ui.onAllNodes(hasText("Command: Read data", substring = true) and hasClickAction()).onFirst().performClick()
        picture("readme_table")
        ui.onNodeWithTag("tab_table").performClick()                 // folds the panel
        picture("readme_signals")
    }

    @Test fun gesturesAndMeasures() {
        capture()
        val pane = ui.onNodeWithTag("signals")
        picture("whole")
        repeat(2) { pane.performTouchInput { doubleClick(Offset(width * 0.4f, height * 0.4f)) } }
        picture("double_tap")
        pane.performTouchInput {
            pinch(Offset(width * 0.45f, height * 0.4f), Offset(width * 0.2f, height * 0.4f), Offset(width * 0.55f, height * 0.4f), Offset(width * 0.95f, height * 0.4f), 400)
        }
        picture("pinch")
        pane.performTouchInput { swipeLeft(width * 0.8f, width * 0.4f, 300) }
        picture("swipe")
        pane.performTouchInput { click(Offset(width * 0.6f, height * 0.25f)) }
        picture("pulse")
        pane.performTouchInput { down(Offset(width * 0.4f, height * 0.4f)) }
        Thread.sleep(900)                                            // the view waits in real time, not in that of the test
        pane.performTouchInput {
            repeat(10) { moveBy(Offset(width * 0.04f, 0f), 30) }
            up()
        }
        panel("measure")
        wait { shows(text(R.string.panels_between_title)) && !shows("…") }
        picture("cursors")
        ui.onNodeWithTag("fit").performClick()
        wait { !shows("…") }
        picture("fit")
        pane.performTouchInput { click(Offset(20f, height * 0.25f)) }
        picture("channel")
        click(text(R.string.signals_cancel))
    }

    @Test fun addsADecoderByHand() {
        capture()
        panel("decoders")
        ui.onNodeWithTag("add_decoder").performClick()
        picture("add")
        ui.onNodeWithTag("decoder_search").performTextInput("lm75")
        picture("search")
        ui.onAllNodes(hasText("LM75", substring = true) and hasClickAction()).onLast().performClick()
        picture("editor")
        ui.onNodeWithTag("decoder_ok").performClick()
        wait { tab.decoders.size == 1 && tab.decoders[0].status.done }
        assertEquals(listOf("i2c", "lm75"), tab.decoders[0].setup.stack.map { it.id })
        assertTrue(tab.decoders[0].status.counts.getValue("1.0") > 0)
    }

    @Test fun triggersAndRepeats() {
        ui.onNodeWithTag("trigger").performClick()
        picture("trigger")
        click(text(R.string.main_cancel))
        Lab.setChannel(3) { it.copy(trigger = "f") }                 // the chip select of the demo
        wait { tab.channels[3].trigger == "f" }
        capture()
        assertEquals(400_000.0, tab.cap!!.trigger.toDouble(), 400_000.0)
        assertTrue(tab.cap!!.trigger >= 0)
        picture("triggered")
        Lab.setSetup { it.copy(limit = 400_000, loop = true) }
        wait { tab.setup.loop }
        val first = tab.cap!!.handle
        ui.onNodeWithTag("run").performClick()
        val seen = HashSet<Long>()
        wait { tab.cap?.handle?.let { if (it != first) seen += it }; seen.size >= 3 }
        ui.onNodeWithTag("run").performClick()
        wait { !tab.running }
    }

    @Test fun comparesTwoCaptures() {
        capture()
        val one = tab.id
        Lab.newTab()
        wait { tab.id != one }
        Lab.setSetup { Setup(device = Device.DEMO, rate = 4_000_000, limit = 2_000_000) }
        wait { tab.setup.limit == 2_000_000L }
        capture()
        panel("compare")
        // the one of this test: whoever uses the phone may have others
        ui.onNodeWithTag("compare_with").performClick()
        ui.onAllNodes(hasText(Lab.state.value.tabs.first { it.id == one }.name) and hasClickAction()).onLast().performClick()
        picture("compare_before")
        ui.onNodeWithTag("compare_go").performClick()
        wait { shows(text(R.string.panels_no_difference)) }
        picture("compare")
    }

    @Test fun menus() {
        for ((name, node) in listOf("files" to hasContentDescription(text(R.string.main_files)), "more" to hasContentDescription(text(R.string.main_more)),
            "settings" to hasContentDescription(text(R.string.main_settings)), "rate" to hasTestTag("rate"), "length" to hasTestTag("length"), "device" to hasTestTag("device"))) {
            ui.onNode(node).performClick()
            picture("menu_$name")
            InstrumentationRegistry.getInstrumentation().uiAutomation.performGlobalAction(android.accessibilityservice.AccessibilityService.GLOBAL_ACTION_BACK)
            Thread.sleep(600)                                        // the system closes it on its own time
            ui.waitForIdle()
        }
        assertTrue(ui.onAllNodesWithTag("run").fetchSemanticsNodes().isNotEmpty())
    }
}
