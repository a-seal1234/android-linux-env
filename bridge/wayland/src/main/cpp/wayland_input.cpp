#include "wayland_bridge_internal.h"

bool WaylandSurfaceServer::isTabletV2Supported() const {
    for (const auto& g : m_globals) {
        if (g.interface == "zwp_tablet_manager_v2") return true;
    }
    return false;
}


    // --- Tablet-v2 Stylus Dispatchers ---
void WaylandSurfaceServer::sendTabletProximity(int toolType, bool inProximity) {
    std::lock_guard<std::mutex> lock(m_inputMutex);
    m_tabletState.toolType = toolType;
    m_tabletState.inProximity = inProximity;
}


void WaylandSurfaceServer::sendTabletMotion(float x, float y, uint32_t pressure,
                  float tiltXDeg, float tiltYDeg,
                  float distance, float rotationDeg) {
    std::lock_guard<std::mutex> lock(m_inputMutex);
    m_tabletState.x_fixed = wl_fixed_from_double(x);
    m_tabletState.y_fixed = wl_fixed_from_double(y);
    m_tabletState.pressure = std::min(pressure, 65535u);
    m_tabletState.tilt_x_fixed = wl_fixed_from_double(tiltXDeg);
    m_tabletState.tilt_y_fixed = wl_fixed_from_double(tiltYDeg);
    m_tabletState.distance_fixed = wl_fixed_from_double(distance);
    m_tabletState.rotation_fixed = wl_fixed_from_double(rotationDeg);
}


void WaylandSurfaceServer::sendTabletButton(uint32_t buttonCode, bool isDown) {
    std::lock_guard<std::mutex> lock(m_inputMutex);
    if (isDown) m_tabletState.buttonMask |= buttonCode;
    else m_tabletState.buttonMask &= ~buttonCode;
}


void WaylandSurfaceServer::sendTabletDown(float x, float y, uint32_t pressure) {
    std::lock_guard<std::mutex> lock(m_inputMutex);
    m_tabletState.x_fixed = wl_fixed_from_double(x);
    m_tabletState.y_fixed = wl_fixed_from_double(y);
    m_tabletState.pressure = std::min(pressure, 65535u);
    m_tabletState.isDown = true;
}


void WaylandSurfaceServer::sendTabletUp() {
    std::lock_guard<std::mutex> lock(m_inputMutex);
    m_tabletState.isDown = false;
    m_tabletState.pressure = 0;
}


    // --- Pointer & Keyboard Dispatchers ---
void WaylandSurfaceServer::dispatchPointerMotionInternal() {
    uint32_t now = nowMillis();
    int32_t x_fixed = wl_fixed_from_double(m_pointerState.x);
    int32_t y_fixed = wl_fixed_from_double(m_pointerState.y);

    for (auto& pair : m_clients) {
        auto& client = pair.second;
        if (client.pointerId > 0 && client.activeSurfaceId > 0) {
            if (!client.pointerEntered) {
                WaylandMessageWriter enter(client.pointerId, 0); // enter
                enter.putUint32(nextSerial());
                enter.putUint32(client.activeSurfaceId);
                enter.putInt32(x_fixed);
                enter.putInt32(y_fixed);
                sendPacket(client.fd, enter);
                client.pointerEntered = true;
            } else {
                WaylandMessageWriter motion(client.pointerId, 2); // motion
                motion.putUint32(now);
                motion.putInt32(x_fixed);
                motion.putInt32(y_fixed);
                sendPacket(client.fd, motion);
            }
            WaylandMessageWriter frame(client.pointerId, 5); // frame
            sendPacket(client.fd, frame);
        }
    }

    // Overlay the cached cursor sprite immediately: pointer motion no longer
    // waits for the compositor to re-blit the whole output.
    drawCursorOverlay();
}


void WaylandSurfaceServer::flushPointerMotion() {
    if (!m_pendingPointerMotion.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_inputMutex);
    if (!m_pendingPointerMotion.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    std::lock_guard<std::recursive_mutex> clientLock(m_mutex);
    dispatchPointerMotionInternal();
}


void WaylandSurfaceServer::sendPointerAbsolute(float x, float y) {
    std::lock_guard<std::mutex> lock(m_inputMutex);
    m_pointerState.x = std::clamp(x, 0.0f, static_cast<float>(m_width));
    m_pointerState.y = std::clamp(y, 0.0f, static_cast<float>(m_height));
    m_pendingPointerMotion.store(true, std::memory_order_release);
    if (m_lastVsyncNs.load(std::memory_order_relaxed) == 0) {
        std::lock_guard<std::recursive_mutex> clientLock(m_mutex);
        m_pendingPointerMotion.store(false, std::memory_order_release);
        dispatchPointerMotionInternal();
    }
}


void WaylandSurfaceServer::sendPointerMotion(float dx, float dy) {
    std::lock_guard<std::mutex> lock(m_inputMutex);
    m_pointerState.x = std::clamp(m_pointerState.x + dx, 0.0f, static_cast<float>(m_width));
    m_pointerState.y = std::clamp(m_pointerState.y + dy, 0.0f, static_cast<float>(m_height));
    m_pendingPointerMotion.store(true, std::memory_order_release);
    if (m_lastVsyncNs.load(std::memory_order_relaxed) == 0) {
        std::lock_guard<std::recursive_mutex> clientLock(m_mutex);
        m_pendingPointerMotion.store(false, std::memory_order_release);
        dispatchPointerMotionInternal();
    }
}


void WaylandSurfaceServer::sendPointerButton(uint32_t buttonCode, bool isDown) {
    flushPointerMotion();
    std::lock_guard<std::mutex> lock(m_inputMutex);
    std::lock_guard<std::recursive_mutex> clientLock(m_mutex);

    // Map button code to Linux evdev
    uint32_t linuxBtn = 272; // default BTN_LEFT
    if (buttonCode == 1 || buttonCode == 272) linuxBtn = 272;      // BTN_LEFT
    else if (buttonCode == 2 || buttonCode == 273) linuxBtn = 273; // BTN_RIGHT
    else if (buttonCode == 4 || buttonCode == 274) linuxBtn = 274; // BTN_MIDDLE
    else if (buttonCode == 8 || buttonCode == 275) linuxBtn = 275; // BTN_SIDE
    else if (buttonCode == 16 || buttonCode == 276) linuxBtn = 276;// BTN_EXTRA
    else linuxBtn = buttonCode;

    if (isDown) m_pointerState.buttonMask |= buttonCode;
    else m_pointerState.buttonMask &= ~buttonCode;

    uint32_t now = nowMillis();
    uint32_t btnSerial = nextSerial();

    for (auto& pair : m_clients) {
        auto& client = pair.second;
        if (client.pointerId > 0 && client.activeSurfaceId > 0) {
            if (!client.pointerEntered) {
                WaylandMessageWriter enter(client.pointerId, 0);
                enter.putUint32(nextSerial());
                enter.putUint32(client.activeSurfaceId);
                enter.putInt32(wl_fixed_from_double(m_pointerState.x));
                enter.putInt32(wl_fixed_from_double(m_pointerState.y));
                sendPacket(client.fd, enter);
                client.pointerEntered = true;
            }
            WaylandMessageWriter btn(client.pointerId, 3); // button
            btn.putUint32(btnSerial);
            btn.putUint32(now);
            btn.putUint32(linuxBtn);
            btn.putUint32(isDown ? 1 : 0);
            sendPacket(client.fd, btn);

            WaylandMessageWriter frame(client.pointerId, 5); // frame
            sendPacket(client.fd, frame);
        }
    }
}


void WaylandSurfaceServer::sendPointerAxis(int axis, float value) {
    flushPointerMotion();
    std::lock_guard<std::mutex> lock(m_inputMutex);
    std::lock_guard<std::recursive_mutex> clientLock(m_mutex);

    uint32_t now = nowMillis();
    int32_t fixedVal = wl_fixed_from_double(-value * 10.0);

    for (auto& pair : m_clients) {
        auto& client = pair.second;
        if (client.pointerId > 0) {
            WaylandMessageWriter ax(client.pointerId, 4); // axis
            ax.putUint32(now);
            ax.putUint32(static_cast<uint32_t>(axis));
            ax.putInt32(fixedVal);
            sendPacket(client.fd, ax);

            WaylandMessageWriter frame(client.pointerId, 5); // frame
            sendPacket(client.fd, frame);
        }
    }
}


    // Android meta-state bits -> XKB mods_depressed bits.
    // META_SHIFT_ON=1, META_ALT_ON=2, META_CTRL_ON=0x1000, META_META_ON=0x10000.
uint32_t WaylandSurfaceServer::modsFromMetaState(uint32_t metaState) {
    uint32_t mods = 0;
    if (metaState & 0x00000001u) mods |= (1u << 0); // Shift
    if (metaState & 0x00001000u) mods |= (1u << 2); // Control
    if (metaState & 0x00000002u) mods |= (1u << 3); // Alt
    if (metaState & 0x00010000u) mods |= (1u << 6); // Super
    return mods;
}


void WaylandSurfaceServer::sendKeyEvent(int scanCode, bool isDown, uint32_t metaState) {
    std::lock_guard<std::mutex> lock(m_inputMutex);
    std::lock_guard<std::recursive_mutex> clientLock(m_mutex);

    uint32_t modBit = 0;
    if (scanCode == 42 || scanCode == 54) modBit = (1 << 0);       // Shift
    else if (scanCode == 58) modBit = (1 << 1);                    // CapsLock
    else if (scanCode == 29 || scanCode == 97) modBit = (1 << 2);  // Ctrl
    else if (scanCode == 56 || scanCode == 100) modBit = (1 << 3); // Alt
    else if (scanCode == 125 || scanCode == 126) modBit = (1 << 6);// Super / Meta

    if (modBit != 0) {
        if (scanCode == 58) {
            if (isDown) m_lockedModifiers ^= modBit;
        } else {
            if (isDown) m_physicalModifiersDown |= modBit;
            else m_physicalModifiersDown &= ~modBit;
        }
    }

    uint32_t metaMods = modsFromMetaState(metaState);
    // Non-modifier keys: synchronize physical modifier tracking with Android's metaState.
    // If metaState shows a modifier was released, clear it from tracked physical state
    // (recovers from missed ACTION_UP when HyperOS swallows modifier releases).
    if (modBit == 0) {
        if (!(metaMods & (1u << 0))) m_physicalModifiersDown &= ~(1u << 0); // Shift
        if (!(metaMods & (1u << 2))) m_physicalModifiersDown &= ~(1u << 2); // Ctrl
        if (!(metaMods & (1u << 3))) m_physicalModifiersDown &= ~(1u << 3); // Alt
    }

    m_depressedModifiers = m_physicalModifiersDown | metaMods;

    uint32_t now = nowMillis();
    uint32_t keySerial = nextSerial();

    for (auto& pair : m_clients) {
        auto& client = pair.second;
        if (client.keyboardId > 0) {
            // Broadcast modifiers BEFORE the key event so clients evaluate
            // the key stroke with the current, up-to-date modifier state.
            if (static_cast<int>(m_depressedModifiers) != client.lastSentModifiers) {
                WaylandMessageWriter modMsg(client.keyboardId, 4); // modifiers
                modMsg.putUint32(nextSerial());
                modMsg.putUint32(m_depressedModifiers);
                modMsg.putUint32(0);
                modMsg.putUint32(m_lockedModifiers);
                modMsg.putUint32(0);
                sendPacket(client.fd, modMsg);
                client.lastSentModifiers = static_cast<int>(m_depressedModifiers);
            }

            if (!client.keyboardEntered && client.activeSurfaceId > 0) {
                WaylandMessageWriter enter(client.keyboardId, 1);
                enter.putUint32(nextSerial());
                enter.putUint32(client.activeSurfaceId);
                enter.putUint32(0); // empty keys array length
                sendPacket(client.fd, enter);
                client.keyboardEntered = true;
            }

            WaylandMessageWriter keyMsg(client.keyboardId, 3); // key
            keyMsg.putUint32(keySerial);
            keyMsg.putUint32(now);
            keyMsg.putUint32(static_cast<uint32_t>(scanCode));
            keyMsg.putUint32(isDown ? 1 : 0);
            sendPacket(client.fd, keyMsg);
        }
    }
}


    // TASK-027: release every tracked depressed modifier (session focus loss /
    // stop) so no Shift 0x1 / Ctrl 0x4 / Alt 0x8 / Super 0x40 bit lingers in the
    // guest. CapsLock locked state is preserved; the change-deduped broadcast is
    // reused so clients only see one modifiers event.
void WaylandSurfaceServer::clearKeyboardModifiers() {
    std::lock_guard<std::mutex> lock(m_inputMutex);
    std::lock_guard<std::recursive_mutex> clientLock(m_mutex);

    m_physicalModifiersDown = 0;
    m_depressedModifiers = 0;

    for (auto& pair : m_clients) {
        auto& client = pair.second;
        if (client.keyboardId > 0 && client.lastSentModifiers != 0) {
            WaylandMessageWriter modMsg(client.keyboardId, 4); // modifiers
            modMsg.putUint32(nextSerial());
            modMsg.putUint32(0);
            modMsg.putUint32(0);
            modMsg.putUint32(m_lockedModifiers);
            modMsg.putUint32(0);
            sendPacket(client.fd, modMsg);
            client.lastSentModifiers = 0;
        }
    }
}


void WaylandSurfaceServer::sendTouchEvent(int action, int touchId, float x, float y) {
    std::lock_guard<std::mutex> lock(m_inputMutex);
    std::lock_guard<std::recursive_mutex> clientLock(m_mutex);

    uint32_t now = nowMillis();
    int32_t x_fixed = wl_fixed_from_double(x);
    int32_t y_fixed = wl_fixed_from_double(y);

    for (auto& pair : m_clients) {
        auto& client = pair.second;
        if (client.touchId > 0 && client.activeSurfaceId > 0) {
            if (action == 0) { // ACTION_DOWN
                WaylandMessageWriter down(client.touchId, 0);
                down.putUint32(nextSerial());
                down.putUint32(now);
                down.putUint32(client.activeSurfaceId);
                down.putInt32(touchId);
                down.putInt32(x_fixed);
                down.putInt32(y_fixed);
                sendPacket(client.fd, down);
            } else if (action == 2) { // ACTION_MOVE
                WaylandMessageWriter motion(client.touchId, 2);
                motion.putUint32(now);
                motion.putInt32(touchId);
                motion.putInt32(x_fixed);
                motion.putInt32(y_fixed);
                sendPacket(client.fd, motion);
            } else if (action == 1 || action == 3) { // ACTION_UP or CANCEL
                WaylandMessageWriter up(client.touchId, 1);
                up.putUint32(nextSerial());
                up.putUint32(now);
                up.putInt32(touchId);
                sendPacket(client.fd, up);
            }
            WaylandMessageWriter frame(client.touchId, 3);
            sendPacket(client.fd, frame);
        }
    }
}

