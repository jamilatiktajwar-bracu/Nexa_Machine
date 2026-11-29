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

        launchIntent!!.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK)
        instrumentation.startActivitySync(launchIntent)

        val device = UiDevice.getInstance(instrumentation)
        assertTrue(
            "Nexa launcher title should become visible",
            device.wait(Until.hasObject(By.text("Nexa Machine")), 20_000)
        )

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
