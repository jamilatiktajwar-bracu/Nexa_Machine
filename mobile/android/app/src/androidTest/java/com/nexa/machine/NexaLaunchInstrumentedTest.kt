package com.nexa.machine

import android.os.SystemClock
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import androidx.test.uiautomator.By
import androidx.test.uiautomator.UiDevice
import androidx.test.uiautomator.Until
import java.io.File
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith

@RunWith(AndroidJUnit4::class)
class NexaLaunchInstrumentedTest {
    @Test
    fun launcherDisplaysNexaAndBackgroundPersistsSnapshotBundle() {
        val instrumentation = InstrumentationRegistry.getInstrumentation()
        val context = instrumentation.targetContext
        val launchIntent = context.packageManager.getLaunchIntentForPackage(context.packageName)
        assertNotNull("Nexa launcher activity must be installed", launchIntent)

        val device = UiDevice.getInstance(instrumentation)
        device.executeShellCommand("am force-stop ${context.packageName}")
        val component = launchIntent!!.component?.flattenToShortString()
        assertNotNull("Nexa launch component must be available", component)
        val launchOutput = device.executeShellCommand("am start -W -n $component")
        device.waitForIdle(10_000)
        val launcherVisible = device.wait(
            Until.hasObject(By.text("Nexa Machine")), 45_000
        )
        if (!launcherVisible) {
            val hierarchy = File(context.cacheDir, "nexa-window-hierarchy.xml")
            runCatching { device.dumpWindowHierarchy(hierarchy) }
            val windowDump = runCatching { hierarchy.readText() }.getOrDefault("unavailable")
            val recentLogcat = runCatching {
                device.executeShellCommand("logcat -d -t 250")
            }.getOrDefault("unavailable")
            throw AssertionError(
                "Nexa launcher title did not become visible. Launch output: $launchOutput. " +
                    "Window hierarchy: $windowDump. Recent logcat: $recentLogcat"
            )
        }

        // MainActivity's ON_STOP observer writes a coordinated VM+disk bundle.
        device.pressHome()
        val manifest = File(context.filesDir, "nexa/snapshot/disks/manifest.txt")
        val deadline = SystemClock.uptimeMillis() + 15_000
        while (!manifest.isFile && SystemClock.uptimeMillis() < deadline) {
            SystemClock.sleep(100)
        }
        assertTrue(
            "Backgrounding Nexa should persist the VM+disk snapshot manifest",
            manifest.isFile && manifest.length() > 0
        )
    }
}
