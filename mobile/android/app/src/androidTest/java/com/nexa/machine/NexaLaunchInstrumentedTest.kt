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
        val launcherDeadline = SystemClock.uptimeMillis() + 45_000
        var launcherVisible = false
        while (!launcherVisible && SystemClock.uptimeMillis() < launcherDeadline) {
            // Hosted emulators occasionally display a transient System UI ANR
            // dialog while starting Compose. Choose Wait rather than dismissing
            // the app so the launch/recovery test can continue and report state.
            val anrVisible = device.wait(
                Until.hasObject(By.textContains("isn't responding")), 300
            )
            if (anrVisible) {
                device.findObject(By.text("Wait"))?.click()
                device.waitForIdle(5_000)
                continue
            }
            launcherVisible = device.wait(
                Until.hasObject(By.text("Nexa Machine")), 1_000
            )
        }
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

        val readyDeadline = SystemClock.uptimeMillis() + 45_000
        var appReady = false
        while (!appReady && SystemClock.uptimeMillis() < readyDeadline) {
            if (device.wait(Until.hasObject(By.textContains("isn't responding")), 300)) {
                device.findObject(By.text("Wait"))?.click()
                device.waitForIdle(5_000)
                continue
            }
            appReady = device.wait(Until.hasObject(By.text("Ready")), 1_000) ||
                device.wait(Until.hasObject(By.text("Workspace restored")), 1_000)
        }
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
