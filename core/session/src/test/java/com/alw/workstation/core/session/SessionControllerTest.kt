package com.alw.workstation.core.session

import com.alw.workstation.core.session.model.StackProfile
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File

class SessionControllerTest {

    @get:Rule
    val tempFolder = TemporaryFolder()

    @Test
    fun testLifecycleTransitions() {
        val controller = SessionController()
        assertEquals(SessionState.Idle, controller.sessionState.value)
        assertNull(controller.getActiveProfile())

        val profile = StackProfile.defaultArchXiaomiPad8()
        val prepResult = controller.prepareSession(profile)
        assertTrue(prepResult.isSuccess)
        assertTrue(controller.sessionState.value is SessionState.Starting)

        controller.updateState(SessionState.Running(profile, uptimeMillis = 1000L))
        assertEquals(profile, controller.getActiveProfile())

        controller.stopSession()
        assertEquals(SessionState.Stopped, controller.sessionState.value)
        assertNull(controller.getActiveProfile())
    }

    @Test
    fun testRejectInvalidProfilePreparation() {
        val controller = SessionController()
        val invalid = StackProfile.defaultArchXiaomiPad8().copy(id = "bad id!")
        val prepResult = controller.prepareSession(invalid)
        assertTrue(prepResult.isFailure)
        assertTrue(controller.sessionState.value is SessionState.Error)
    }

    @Test
    fun termuxVaDaemonLifecycleTiesToSessionState() {
        // TASK-048: the daemon starts on a LD_FAST + FREEDRENO_KGSL Running state
        // and is terminated + socket-purged on session stop.
        val socketDir = tempFolder.newFolder("termux-va")
        val manager = TermuxVaDaemonManager(
            daemonBinaryPath = "/nativeLibs/lib_termux_va.so",
            socketDir = socketDir,
            processStarter = { _, _ -> FakeProcess() },
            socketPoller = { _, _ -> true }
        )
        val controller = SessionController(termuxVaDaemonManager = manager)
        val profile = StackProfile.defaultArchXiaomiPad8().copy(
            executionBackend = StackProfile.ExecutionBackend.LD_FAST
        )

        controller.updateState(SessionState.Running(profile))
        assertTrue("daemon must start on LD_FAST+KGSL running", manager.isRunning)

        controller.stopSession()
        assertFalse("daemon must stop on session stop", manager.isRunning)
    }
}
