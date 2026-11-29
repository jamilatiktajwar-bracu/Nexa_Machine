package com.nexa.machine

import android.content.Intent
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

        // Do not force-stop the target package from its own instrumentation
        // process: Android terminates the attached AndroidJUnitRunner too.
        // The emulator recovery script performs process-kill/relaunch tests
        // after this instrumentation process has exited.
        launchIntent!!.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK)
        instrumentation.startActivitySync(launchIntent)

        val device = UiDevice.getInstance(instrumentation)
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
                "Nexa launcher title did not become visible. " +
                    "Window hierarchy: $windowDump. Recent logcat: $recentLogcat"
            )
        }

        val appReady = device.wait(Until.hasObject(By.text("Ready")), 45_000) ||
            device.wait(Until.hasObject(By.text("Workspace restored")), 45_000)
        if (!appReady) {
            val hierarchy = File(context.cacheDir, "nexa-startup-hierarchy.xml")
            runCatching { device.dumpWindowHierarchy(hierarchy) }
            val windowDump = runCatching { hierarchy.readText() }.getOrDefault("unavailable")
            throw AssertionError(
                "Nexa UI appeared but native session did not reach Ready/Workspace restored. " +
                    "Window hierarchy: $windowDump"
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
