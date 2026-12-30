package org.lizardapps.logic

import android.content.pm.ActivityInfo
import android.graphics.Bitmap
import android.net.Uri
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.test.doubleClick
import androidx.compose.ui.test.hasText
import androidx.compose.ui.test.junit4.v2.createAndroidComposeRule
import androidx.compose.ui.test.onAllNodesWithTag
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performTouchInput
import androidx.test.platform.app.InstrumentationRegistry
import org.lizardapps.logic.ui.GuidePrefs
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import java.io.File

/**
 * The way of somebody who has never used a logic analyzer, in tabs that are closed at the end. Whether the start guide was put away is left as it was.
 * Leaves pictures in the folder files/screens of the application.
 */
class GuideTest {
    @get:Rule val ui = createAndroidComposeRule<MainActivity>()
    private lateinit var before: Set<String>
    private var current = ""
    private var hidden = false
    private val tab get() = Lab.state.value.tab!!

    private fun wait(what: () -> Boolean) = ui.waitUntil(20_000, what)
    private fun there(tag: String) = ui.onAllNodesWithTag(tag).fetchSemanticsNodes(false).isNotEmpty()
    private fun shows(t: String) = ui.onAllNodes(hasText(t, substring = true)).fetchSemanticsNodes(false).isNotEmpty()
    private fun tap(tag: String) {
        wait { there(tag) }
        ui.onNodeWithTag(tag).performClick()
    }
    private fun captured() = tab.cap?.state == CapState.DONE && !tab.running && !tab.busy

    private fun picture(name: String) {
        ui.waitForIdle()
        Thread.sleep(700)                                            // the signals are drawn with what another thread brings
        val b = InstrumentationRegistry.getInstrumentation().uiAutomation.takeScreenshot() ?: return
        val small = Bitmap.createScaledBitmap(b.copy(Bitmap.Config.ARGB_8888, false), b.width / 2, b.height / 2, true)
        File(ui.activity.filesDir, "screens").apply { mkdirs() }.resolve("$name.png").outputStream().use { small.compress(Bitmap.CompressFormat.PNG, 100, it) }
    }

    @Before fun emptyTab() {
        wait { Lab.state.value.python == PythonState.READY && Lab.state.value.tabs.isNotEmpty() }
        before = Lab.state.value.tabs.map { it.id }.toSet()
        current = Lab.state.value.current
        hidden = GuidePrefs.hidden(ui.activity)
        GuidePrefs.hide(ui.activity, false)
        ui.activityRule.scenario.recreate()
        Lab.newTab()
        wait { tab.id !in before }
    }

    @After fun close() {
        Lab.stop()
        wait { Lab.state.value.tabs.none { it.running } }
        Lab.state.value.tabs.filter { it.id !in before }.forEach { Lab.closeTab(it.id) }
        wait { Lab.state.value.tabs.all { it.id in before } }
        Lab.select(current)
        GuidePrefs.hide(ui.activity, hidden)
    }

    /** Three taps: the example, "find out" and "add". */
    private fun threeTaps(prefix: String) {
        wait { there("example") }
        picture("${prefix}_start")
        tap("example")
        wait { captured() && there("find") }
        picture("${prefix}_captured")
        tap("find")
        wait { there("add_uart") }
        assertTrue(shows("115200"))
        picture("${prefix}_found")
        tap("add_uart")
        wait { tab.decoders.size == 1 && tab.decoders[0].status.done }
        assertTrue(tab.decoders[0].status.error.isEmpty())
        wait { shows("temp=21.") }                                   // the decoded text, without touching anything else
        picture("${prefix}_text")
    }

    @Test fun fromNothingToTextInThreeTaps() = threeTaps("up")

    @Test fun lyingDown() {
        ui.activity.requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE
        Thread.sleep(1500)
        ui.waitForIdle()
        threeTaps("lying")
        ui.activityRule.scenario.onActivity { it.requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED }
    }

    /** Eight channels of which only the first moves, and only at the beginning; or none at all. */
    private fun openRaw(moves: Boolean) {
        val file = File(ui.activity.cacheDir, "guide-test.bin")
        file.writeBytes(ByteArray(100_000) { i -> if (moves && i < 2000 && i / 100 % 2 == 1) 1 else 0 })
        Lab.open(Uri.fromFile(file), 1_000_000, 8)
        wait { (tab.cap?.count ?: 0) == 100_000L && captured() }
        file.delete()
    }

    @Test fun quietChannelsAndTheWayBack() {
        openRaw(true)
        wait { there("show_all") }
        assertTrue(!there("take_me"))
        picture("quiet_hidden")
        repeat(3) {
            ui.onNodeWithTag("signals").performTouchInput { doubleClick(Offset(width * 0.85f, height * 0.5f)) }
            Thread.sleep(400)
        }
        wait { there("take_me") }
        picture("lost")
        tap("take_me")
        wait { !there("take_me") }
        picture("found_again")
        tap("show_all")
        picture("quiet_shown")
    }

    @Test fun nothingMovedIsSaidWithItsCauses() {
        openRaw(false)
        tap("find")
        wait { shows(ui.activity.getString(R.string.guide_quiet)) }
        assertTrue(shows("GND"))
        picture("nothing")
    }

    @Test fun tooSlowOffersAFasterCapture() {
        Lab.setSetup { Setup(device = Device.DEMO, rate = 4_000_000, limit = 800_000) }
        wait { tab.setup.device == Device.DEMO && tab.setup.limit == 800_000L }
        tap("run")
        wait { captured() }
        tap("find")
        wait { there("faster") }
        picture("slow")
        tap("faster")
        wait { captured() && tab.cap?.rate == 8_000_000L }
        assertEquals(1_600_000L, tab.cap!!.count)
    }

    @Test fun helpPresetsAndStartWhen() {
        tap("guide_hide")
        wait { !there("example") }
        picture("hidden")
        tap("help_button")
        wait { there("help") }
        picture("help")
        InstrumentationRegistry.getInstrumentation().uiAutomation.performGlobalAction(android.accessibilityservice.AccessibilityService.GLOBAL_ACTION_BACK)
        wait { !there("help") }
        Lab.setSetup { Setup(device = Device.DEMO) }
        wait { tab.setup.device == Device.DEMO }
        tap("preset")
        picture("preset")
        ui.onAllNodes(hasText(ui.activity.getString(R.string.guide_preset_long_for)), true).apply { get(0).performClick() }
        wait { tab.setup.rate == 500_000L && tab.setup.limit == 15_000_000L }
        tap("trigger")
        picture("start_when")
        ui.onNode(hasText(ui.activity.getString(R.string.guide_down))).performClick()
        picture("start_when_down")
        ui.onNode(hasText(ui.activity.getString(R.string.main_use))).performClick()
        wait { tab.channels[0].trigger == "f" }
        picture("waits")
    }
}
