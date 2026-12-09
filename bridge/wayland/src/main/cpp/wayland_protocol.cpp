#include "wayland_bridge_internal.h"


    // Sends wl_surface.enter(wl_output) once per surface. Nested compositors such as
    // Aquamarine wait for the output enter event to latch the output scale/refresh and
    // to start driving their render loop (Hyprland's startCompositor -> .socket.sock).
void WaylandSurfaceServer::sendSurfaceEnterIfNeeded(WaylandClient& client, ClientSurface& surface) {
    if (surface.enteredOutput || client.outputId == 0 || surface.surfaceId == 0)
        return;
    WaylandMessageWriter enter(surface.surfaceId, 0); // wl_surface.enter(output)
    enter.putUint32(client.outputId);
    sendPacket(client.fd, enter);
    surface.enteredOutput = true;
    LOGI("Sent wl_surface.enter(output=%u) to surface %u", client.outputId, surface.surfaceId);
}


    // Process a single Wayland message from a client
void WaylandSurfaceServer::dispatchMessage(WaylandClient& client, uint32_t objId, uint16_t opcode,
                 const uint8_t* payload, size_t payloadLen) {
    WaylandMessageReader reader(payload, payloadLen);

    // 1. wl_display requests (objId == 1)
    if (objId == 1) {
        if (opcode == 0) {
            // wl_display.sync(callback_id)
            uint32_t callbackId = reader.readUint32();
            WaylandMessageWriter reply(callbackId, 0); // wl_callback.done(serial)
            reply.putUint32(nextSerial());
            sendPacket(client.fd, reply);
        } else if (opcode == 1) {
            // wl_display.get_registry(registry_id)
            uint32_t registryId = reader.readUint32();
            client.registryId = registryId;

            // Announce all registered globals immediately
            for (const auto& g : m_globals) {
                WaylandMessageWriter reply(registryId, 0); // wl_registry.global(name, interface, version)
                reply.putUint32(g.name);
                reply.putString(g.interface);
                reply.putUint32(g.version);
                sendPacket(client.fd, reply);
            }
        }
        return;
    }

    // 2. wl_registry requests (objId == client.registryId)
    if (client.registryId > 0 && objId == client.registryId) {
        if (opcode == 0) {
            // wl_registry.bind(name, interface, version, new_id)
            [[maybe_unused]] uint32_t name = reader.readUint32();
            std::string iface = reader.readString();
            [[maybe_unused]] uint32_t version = reader.readUint32();
            uint32_t newId = reader.readUint32();

            if (iface == "wl_shm") {
                client.shmId = newId;
                // Announce supported pixel formats (ARGB8888 = 0, XRGB8888 = 1)
                WaylandMessageWriter f0(newId, 0); // wl_shm.format
                f0.putUint32(0); // ARGB8888
                sendPacket(client.fd, f0);

                WaylandMessageWriter f1(newId, 0);
                f1.putUint32(1); // XRGB8888
                sendPacket(client.fd, f1);
            } else if (iface == "wl_compositor") {
                client.compositorId = newId;
            } else if (iface == "wl_output") {
                client.outputId = newId;
                // Send output geometry (x, y, physical_w_mm, physical_h_mm, subpixel, make, model, transform)
                WaylandMessageWriter geom(newId, 0);
                geom.putInt32(0); geom.putInt32(0);
                geom.putInt32(240); geom.putInt32(160);
                geom.putInt32(0); // unknown subpixel
                geom.putString("Xiaomi"); geom.putString("Pad 8 (3200x2136)");
                geom.putInt32(0); // normal transform
                sendPacket(client.fd, geom);

                // Send output mode (flags, width, height, refresh_mHz)
                WaylandMessageWriter mode(newId, 1);
                mode.putUint32(0x1 | 0x2); // current | preferred
                mode.putInt32(scaledWidth());
                mode.putInt32(scaledHeight());
                mode.putInt32(static_cast<int32_t>(getRefreshRate() * 1000.0f));
                sendPacket(client.fd, mode);

                // Send scale factor
                WaylandMessageWriter scale(newId, 3);
                scale.putInt32(std::max(1, static_cast<int>(m_scale)));
                sendPacket(client.fd, scale);

                // Send name (v4)
                WaylandMessageWriter nameMsg(newId, 4);
                nameMsg.putString("WL-1");
                sendPacket(client.fd, nameMsg);

                // Send description (v4)
                WaylandMessageWriter descMsg(newId, 5);
                descMsg.putString("Xiaomi Pad 8 3200x2136 144Hz");
                sendPacket(client.fd, descMsg);

                // Send done
                WaylandMessageWriter done(newId, 2);
                sendPacket(client.fd, done);
            } else if (iface == "wl_seat") {
                client.seatId = newId;
                // Capabilities: 1 (pointer) | 2 (keyboard) | 4 (touch)
                WaylandMessageWriter caps(newId, 0);
                caps.putUint32(1 | 2 | 4);
                sendPacket(client.fd, caps);

                WaylandMessageWriter nameMsg(newId, 1);
                nameMsg.putString("seat0");
                sendPacket(client.fd, nameMsg);
            } else if (iface == "xdg_wm_base") {
                client.xdgWmBaseId = newId;
            } else if (iface == "wl_subcompositor") {
                client.subcompositorId = newId;
            } else if (iface == "wl_data_device_manager") {
                client.dataDeviceManagerId = newId;
            } else if (iface == "zxdg_decoration_manager_v1") {
                client.decorationManagerId = newId;
            } else if (iface == "zwp_tablet_manager_v2") {
                client.tabletManagerId = newId;
            } else if (iface == "wp_single_pixel_buffer_manager_v1") {
                client.singlePixelBufferManagerId = newId;
            } else if (iface == "wp_viewporter") {
                client.viewporterId = newId;
            } else if (iface == "zwp_pointer_constraints_v1") {
                client.pointerConstraintsId = newId;
            } else if (iface == "wp_presentation") {
                client.presentationId = newId;
                WaylandMessageWriter clockMsg(newId, 0); // wp_presentation.clock_id
                clockMsg.putUint32(1); // CLOCK_MONOTONIC
                sendPacket(client.fd, clockMsg);
            } else if (iface == "xdg_toplevel_icon_manager_v1") {
                client.toplevelIconManagerId = newId;
            } else if (iface == "zwp_keyboard_shortcuts_inhibit_manager_v1") {
                client.shortcutsInhibitManagerId = newId;
            } else if (iface == "zwp_linux_explicit_synchronization_v1") {
                client.explicitSyncManagerId = newId;
                LOGI("registry bind: %s v%u (explicit sync enabled)", iface.c_str(), version);
            } else if (iface == "zwp_linux_dmabuf_v1") {
                client.dmabufId = newId;
                // v1/v2 legacy format + v3 modifier events
                const uint32_t formats[2] = { DRM_FORMAT_ARGB8888, DRM_FORMAT_XRGB8888 };
                for (uint32_t fmt : formats) {
                    WaylandMessageWriter f(newId, 0); // format
                    f.putUint32(fmt);
                    sendPacket(client.fd, f);

                    WaylandMessageWriter mod(newId, 1); // modifier(format, hi, lo) (v3+)
                    mod.putUint32(fmt);
                    mod.putUint32(0); // modifier_hi
                    mod.putUint32(0); // modifier_lo
                    sendPacket(client.fd, mod);
                }
            }
        }
        return;
    }

    // 2b. zwp_linux_dmabuf_v1 requests
    if (client.dmabufId > 0 && objId == client.dmabufId) {
        if (opcode == 0) {
            client.dmabufId = 0;
        } else if (opcode == 1) {
            // create_params(new_id)
            uint32_t paramsId = reader.readUint32();
            DmabufParams params;
            params.id = paramsId;
            client.dmabufParams[paramsId] = params;
        } else if (opcode == 2) {
            // get_default_feedback(new_id)
            uint32_t feedbackId = reader.readUint32();
            client.dmabufFeedbacks.insert(feedbackId);
            sendDmabufFeedback(client.fd, feedbackId);
        } else if (opcode == 3) {
            // get_surface_feedback(new_id, surface)
            uint32_t feedbackId = reader.readUint32();
            [[maybe_unused]] uint32_t surfaceId = reader.readUint32();
            client.dmabufFeedbacks.insert(feedbackId);
            sendDmabufFeedback(client.fd, feedbackId);
        }
        return;
    }

    // 2c. zwp_linux_dmabuf_feedback_v1 requests
    if (client.dmabufFeedbacks.count(objId) > 0) {
        if (opcode == 0) {
            client.dmabufFeedbacks.erase(objId);
        }
        return;
    }

    // 2d. zwp_linux_buffer_params_v1 requests
    auto paramsIt = client.dmabufParams.find(objId);
    if (paramsIt != client.dmabufParams.end()) {
        auto& params = paramsIt->second;
        if (opcode == 0) {
            client.dmabufParams.erase(paramsIt);
        } else if (opcode == 1) {
            // add(fd, plane_idx, offset, stride, modifier_hi, modifier_lo)
            DmabufPlane plane;
            plane.fd = client.pendingFd;
            client.pendingFd = -1; // consumed
            plane.planeIdx = reader.readUint32();
            plane.offset = reader.readUint32();
            plane.stride = reader.readUint32();
            uint32_t modHi = reader.readUint32();
            uint32_t modLo = reader.readUint32();
            plane.modifier = (static_cast<uint64_t>(modHi) << 32) | modLo;
            if (plane.fd < 0) {
                LOGE("dmabuf params.add without an fd (plane %u)", plane.planeIdx);
            }
            params.planes.push_back(plane);
        } else if (opcode == 2 || opcode == 3) {
            // create(new_id, width, height, format, flags) | create_immediate(...)
            uint32_t bufferId = reader.readUint32();
            int32_t width = reader.readInt32();
            int32_t height = reader.readInt32();
            uint32_t format = reader.readUint32();
            uint32_t flags = reader.readUint32();

            auto buf = std::make_shared<DmabufBuffer>();
            buf->bufferId = bufferId;
            buf->width = width;
            buf->height = height;
            buf->format = format;
            buf->flags = flags;
            buf->planes = std::move(params.planes);
            params.planes.clear();
            client.dmabufBuffers[bufferId] = buf;

            LOGI("dmabuf buffer %u created: %dx%d fmt=0x%x planes=%zu (path=%s)",
                 bufferId, width, height, format, buf->planes.size(),
                 (opcode == 3 ? "immediate" : "deferred"));

            if (opcode == 2) {
                // zwp_linux_buffer_params_v1.created(new_id)
                WaylandMessageWriter created(objId, 0);
                created.putUint32(bufferId);
                sendPacket(client.fd, created);
            }
            if (opcode == 2) client.dmabufParams.erase(paramsIt);
        }
        return;
    }

    // 2e. zwp_linux_explicit_synchronization_v1 requests
    if (client.explicitSyncManagerId > 0 && objId == client.explicitSyncManagerId) {
        if (opcode == 0) {
            client.explicitSyncManagerId = 0;
        } else if (opcode == 1) {
            // get_synchronization(new_id, surface)
            uint32_t syncId = reader.readUint32();
            uint32_t surfaceId = reader.readUint32();
            auto sIt = client.surfaces.find(surfaceId);
            if (sIt != client.surfaces.end()) {
                sIt->second.syncId = syncId;
                client.surfaceSynchronizations[syncId] = surfaceId;
                LOGI("explicit sync: surface_synchronization %u bound to wl_surface %u",
                     syncId, surfaceId);
            } else {
                LOGW("explicit sync: get_synchronization for unknown wl_surface %u", surfaceId);
            }
        }
        return;
    }

    // 2f. zwp_linux_surface_synchronization_v1 requests
    auto syncIt = client.surfaceSynchronizations.find(objId);
    if (syncIt != client.surfaceSynchronizations.end()) {
        auto sIt = client.surfaces.find(syncIt->second);
        if (sIt == client.surfaces.end()) {
            client.surfaceSynchronizations.erase(syncIt);
            return;
        }
        auto& surface = sIt->second;
        if (opcode == 0) {
            // destroy()
            surface.syncId = 0;
            if (surface.acquireFenceFd >= 0) {
                close(surface.acquireFenceFd);
                surface.acquireFenceFd = -1;
            }
            client.surfaceSynchronizations.erase(syncIt);
        } else if (opcode == 1) {
            // set_acquire_fence(fd)
            if (client.pendingFd >= 0) {
                if (surface.acquireFenceFd >= 0) close(surface.acquireFenceFd);
                surface.acquireFenceFd = client.pendingFd;
                client.pendingFd = -1; // consumed
            } else {
                LOGW("explicit sync: set_acquire_fence without an fd (surface %u)",
                     surface.surfaceId);
            }
        } else if (opcode == 2) {
            // get_release(new_id)
            surface.bufferReleaseIds.push_back(reader.readUint32());
        }
        return;
    }

    // 3. wl_shm requests
    if (client.shmId > 0 && objId == client.shmId) {
        if (opcode == 0) {
            // wl_shm.create_pool(pool_id, fd, size)
            uint32_t poolId = reader.readUint32();
            int32_t size = reader.readInt32();

            auto storage = std::make_shared<ShmPoolStorage>();
            storage->size = size;
            storage->fd = client.pendingFd;
            client.pendingFd = -1; // Consumed

            if (storage->fd >= 0 && storage->size > 0) {
                storage->mappedData = reinterpret_cast<uint8_t*>(
                    mmap(nullptr, storage->size, PROT_READ, MAP_SHARED, storage->fd, 0)
                );
                if (storage->mappedData == MAP_FAILED) {
                    LOGE("mmap failed for pool %u: %s", poolId, strerror(errno));
                    storage->mappedData = nullptr;
                } else {
                    LOGI("wl_shm_pool %u created (fd: %d, size: %d, mapped: %p)",
                         poolId, storage->fd, storage->size, storage->mappedData);
                }
            }
            ShmPool pool;
            pool.poolId = poolId;
            pool.storage = storage;
            client.shmPools[poolId] = pool;
        }
        return;
    }

    // 4. wl_shm_pool requests
    auto poolIt = client.shmPools.find(objId);
    if (poolIt != client.shmPools.end()) {
        if (opcode == 0) {
            // wl_shm_pool.create_buffer(id, offset, width, height, stride, format)
            uint32_t bufferId = reader.readUint32();
            int32_t offset = reader.readInt32();
            int32_t width = reader.readInt32();
            int32_t height = reader.readInt32();
            int32_t stride = reader.readInt32();
            uint32_t format = reader.readUint32();

            ShmBuffer buf;
            buf.bufferId = bufferId;
            buf.storage = poolIt->second.storage;
            buf.offset = offset;
            buf.width = width;
            buf.height = height;
            buf.stride = stride;
            buf.format = format;

            client.buffers[bufferId] = buf;
        } else if (opcode == 1) {
            // wl_shm_pool.destroy: Destroy protocol object, keep storage alive via buffers
            client.shmPools.erase(poolIt);
        }
        return;
    }

    // 4b. wl_buffer requests
    auto bufIt = client.buffers.find(objId);
    if (bufIt != client.buffers.end()) {
        if (opcode == 0) {
            // wl_buffer.destroy
            client.buffers.erase(bufIt);
        }
        return;
    }

    auto dmabufBufIt = client.dmabufBuffers.find(objId);
    if (dmabufBufIt != client.dmabufBuffers.end()) {
        if (opcode == 0) {
            // wl_buffer.destroy: release imported plane fds
            client.dmabufBuffers.erase(dmabufBufIt);
        }
        return;
    }

    // 5. wl_compositor requests
    if (client.compositorId > 0 && objId == client.compositorId) {
        if (opcode == 0) {
            // wl_compositor.create_surface(new_id)
            uint32_t surfaceId = reader.readUint32();
            ClientSurface s;
            s.surfaceId = surfaceId;
            client.surfaces[surfaceId] = s;
            sendSurfaceEnterIfNeeded(client, client.surfaces[surfaceId]);
        }
        return;
    }

    // 6. wl_surface requests
    auto surfIt = client.surfaces.find(objId);
    if (surfIt != client.surfaces.end()) {
        auto& surface = surfIt->second;
        if (opcode == 0) {
            // wl_surface.destroy
            if (surface.acquireFenceFd >= 0) {
                close(surface.acquireFenceFd);
                surface.acquireFenceFd = -1;
            }
            client.surfaces.erase(surfIt);
        } else if (opcode == 1) {
            // wl_surface.attach(buffer_id, x, y)
            uint32_t bufferId = reader.readUint32();
            surface.attachedBufferId = bufferId;
        } else if (opcode == 3) {
            // wl_surface.frame(callback_id)
            uint32_t callbackId = reader.readUint32();
            surface.frameCallbacks.push_back(callbackId);
            LOGI("wl_surface %u: frame callback %u registered", surface.surfaceId, callbackId);
        } else if (opcode == 6) {
            // wl_surface.commit() -> Blit the active window buffer!
            LOGI("wl_surface %u: commit (buffer=%u, frameCallbacks=%zu, xdg=%d, cursor=%d)",
                 surface.surfaceId, surface.attachedBufferId,
                 surface.frameCallbacks.size(), surface.isXdgSurface ? 1 : 0,
                 surface.isCursor ? 1 : 0);
            sendSurfaceEnterIfNeeded(client, surface);
            // TASK-029: explicit sync — the guest's producer may still be writing
            // the buffer, so wait for its acquire fence before reading pixels.
            if (surface.acquireFenceFd >= 0) {
                waitOnAcquireFence(surface.acquireFenceFd, 100);
                surface.acquireFenceFd = -1;
            }
            const bool mapped = surface.attachedBufferId > 0;
            bool gpuPresented = false;
            int32_t attachW = 0, attachH = 0;
            auto dbIt = client.dmabufBuffers.find(surface.attachedBufferId);
            if (mapped && dbIt != client.dmabufBuffers.end()) {
                attachW = dbIt->second->width;
                attachH = dbIt->second->height;
            }
            // TASK-035: a surface mapped, unmapped or resized changes the
            // composition — the next present does a clean full-frame upload.
            if (mapped != surface.mapped ||
                (mapped && (attachW != surface.lastBufWidth ||
                            attachH != surface.lastBufHeight))) {
                m_fullFrameUploadPending = true;
            }
            surface.mapped = mapped;
            surface.lastBufWidth = attachW;
            surface.lastBufHeight = attachH;
            if (surface.attachedBufferId > 0) {
                if (dbIt != client.dmabufBuffers.end()) {
                    const auto& dbuf = dbIt->second;
                    bool isMainSurface = surface.isXdgSurface
                                         || (!surface.isCursor && dbuf->width >= 320 && dbuf->height >= 240);
                    if (isMainSurface) {
                        gpuPresented = importAndRenderDmabuf(dbuf);
                    } else if (surface.isCursor) {
                        captureCursorFromDmabuf(dbuf);
                        drawCursorOverlay();
                    }
                    // With explicit sync the release is delivered through the
                    // client's zwp_linux_buffer_release_v1 objects (below); keeping
                    // wl_buffer.release as well would let the guest overwrite the
                    // buffer while the compositor still reads it.
                    if (surface.bufferReleaseIds.empty()) {
                        WaylandMessageWriter releaseMsg(surface.attachedBufferId, 0);
                        sendPacket(client.fd, releaseMsg);
                        LOGI("wl_buffer %u: release sent (dmabuf)", surface.attachedBufferId);
                    }
                }

                auto bIt = client.buffers.find(surface.attachedBufferId);
                if (bIt != client.buffers.end()) {
                    const auto& buf = bIt->second;
                    // Never blit cursor surfaces as the fullscreen window!
                    // Only blit if it is an xdg_surface or a main display buffer (>= 320x240)
                    bool isMainSurface = surface.isXdgSurface || (!surface.isCursor && buf.width >= 320 && buf.height >= 240);
                    if (isMainSurface && buf.storage && buf.storage->mappedData != nullptr) {
                        const uint8_t* pixels = buf.storage->mappedData + buf.offset;
                        blitBufferToWindow(pixels, buf.width, buf.height,
                                           buf.stride, buf.format);
                        gpuPresented = true;
                    } else if (surface.isCursor) {
                        // Cache the client cursor sprite for the overlay compositor.
                        captureCursorImage(buf);
                        drawCursorOverlay();
                    }

                    // Send wl_buffer.release event so client knows buffer is available for reuse
                    if (surface.bufferReleaseIds.empty()) {
                        WaylandMessageWriter releaseMsg(surface.attachedBufferId, 0);
                        sendPacket(client.fd, releaseMsg);
                    }
                }
            }

            // Explicit sync: answer the release objects created for this commit with
            // a fence that fires once the GL work has finished reading the buffer.
            sendExplicitBufferRelease(client.fd, surface, gpuPresented);

            if (!surface.isCursor) {
                client.activeSurfaceId = objId;
            }

            // Queue frame callbacks; they are flushed on the host VSync tick so the
            // client's render loop is paced by the display instead of spinning.
            for (uint32_t cb : surface.frameCallbacks) {
                LOGI("wl_surface %u: frame callback %u queued for VSync", surface.surfaceId, cb);
                queueFrameCallback(client.fd, cb);
            }
            surface.frameCallbacks.clear();

            // Send presentation feedback events (wp_presentation_feedback.presented)
            if (!surface.presentationFeedbacks.empty()) {
                struct timespec ts;
                clock_gettime(CLOCK_MONOTONIC, &ts);
                uint32_t tv_sec_hi = static_cast<uint32_t>(static_cast<uint64_t>(ts.tv_sec) >> 32);
                uint32_t tv_sec_lo = static_cast<uint32_t>(ts.tv_sec & 0xFFFFFFFF);
                uint32_t tv_nsec = static_cast<uint32_t>(ts.tv_nsec);
                uint32_t refresh_nsec = static_cast<uint32_t>(1000000000.0f / std::max(1.0f, getRefreshRate()));

                for (uint32_t fb : surface.presentationFeedbacks) {
                    WaylandMessageWriter p(fb, 1); // presented
                    p.putUint32(tv_sec_hi);
                    p.putUint32(tv_sec_lo);
                    p.putUint32(tv_nsec);
                    p.putUint32(refresh_nsec);
                    p.putUint32(0); // seq_hi
                    p.putUint32(static_cast<uint32_t>(m_frameCount)); // seq_lo
                    p.putUint32(0x1); // KIND_VSYNC
                    sendPacket(client.fd, p);
                }
                surface.presentationFeedbacks.clear();
            }
        }
        return;
    }

    // 7. wl_seat requests
    if (client.seatId > 0 && objId == client.seatId) {
        if (opcode == 0) {
            // wl_seat.get_pointer(new_id)
            client.pointerId = reader.readUint32();
            client.pointerEntered = false;
        } else if (opcode == 1) {
            // wl_seat.get_keyboard(new_id)
            client.keyboardId = reader.readUint32();
            client.keyboardEntered = false;

            // Send keymap(format = 1, fd, size): opcode 0
            uint32_t keymapSize = 0;
            int kmFd = createXkbKeymapFd(&keymapSize);
            if (kmFd >= 0) {
                WaylandMessageWriter kmMsg(client.keyboardId, 0);
                kmMsg.putUint32(1); // WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1
                kmMsg.putUint32(keymapSize);
                sendPacketWithFd(client.fd, kmMsg, kmFd);
                close(kmFd);
            }

            // Send repeat_info(rate = 25, delay = 300): opcode 5
            WaylandMessageWriter rpt(client.keyboardId, 5);
            rpt.putInt32(25);
            rpt.putInt32(300);
            sendPacket(client.fd, rpt);
        } else if (opcode == 2) {
            // wl_seat.get_touch(new_id)
            client.touchId = reader.readUint32();
        } else if (opcode == 3) {
            // wl_seat.release
            client.seatId = 0;
        }
        return;
    }

    // 7b. wl_pointer requests
    if (client.pointerId > 0 && objId == client.pointerId) {
        if (opcode == 0) {
            // wl_pointer.set_cursor(serial, surface_id, hotspot_x, hotspot_y)
            uint32_t serial = reader.readUint32();
            uint32_t cursorSurfId = reader.readUint32();
            int32_t hx = reader.readInt32();
            int32_t hy = reader.readInt32();
            (void)serial;
            m_cursorImage.hotX = std::max(0, hx);
            m_cursorImage.hotY = std::max(0, hy);
            LOGI("wl_pointer.set_cursor: surface=%u hotspot=(%d,%d)", cursorSurfId, hx, hy);
            if (cursorSurfId > 0) {
                client.surfaces[cursorSurfId].isCursor = true;
            } else {
                // set_cursor(NULL) hides the cursor.
                m_cursorImage.pixels.clear();
                m_cursorImage.width = 0;
                m_cursorImage.height = 0;
                m_cursorDrawnX = -1;
                m_cursorDrawnY = -1;
            }
        } else if (opcode == 1) {
            // wl_pointer.release
            client.pointerId = 0;
        }
        return;
    }

    // 8. xdg_wm_base requests
    if (client.xdgWmBaseId > 0 && objId == client.xdgWmBaseId) {
        if (opcode == 0) {
            // xdg_wm_base.destroy
            client.xdgWmBaseId = 0;
        } else if (opcode == 1) {
            // xdg_wm_base.create_positioner(new_id)
            uint32_t posId = reader.readUint32();
            client.xdgPositioners[posId] = {posId};
        } else if (opcode == 2) {
            // xdg_wm_base.get_xdg_surface(new_id, surface_id)
            uint32_t newId = reader.readUint32();
            uint32_t surfId = reader.readUint32();
            XdgSurface xs;
            xs.id = newId;
            xs.surfaceId = surfId;
            client.xdgSurfaces[newId] = xs;
            client.surfaces[surfId].isXdgSurface = true;
            client.activeSurfaceId = surfId;
            sendSurfaceEnterIfNeeded(client, client.surfaces[surfId]);
        } else if (opcode == 3) {
            // xdg_wm_base.pong(serial)
        }
        return;
    }

    // 9. xdg_positioner requests
    auto posIt = client.xdgPositioners.find(objId);
    if (posIt != client.xdgPositioners.end()) {
        if (opcode == 0) {
            client.xdgPositioners.erase(posIt);
        }
        return;
    }

    // 10. xdg_surface requests
    auto xdgSurfIt = client.xdgSurfaces.find(objId);
    if (xdgSurfIt != client.xdgSurfaces.end()) {
        auto& xs = xdgSurfIt->second;
        if (opcode == 0) {
            // xdg_surface.destroy
            client.xdgSurfaces.erase(xdgSurfIt);
        } else if (opcode == 1) {
            // xdg_surface.get_toplevel(new_id)
            uint32_t toplevelId = reader.readUint32();
            XdgToplevel tl;
            tl.id = toplevelId;
            tl.surfaceId = xs.surfaceId;
            client.xdgToplevels[toplevelId] = tl;
            xs.toplevelId = toplevelId;
            client.activeSurfaceId = xs.surfaceId;

            // Send xdg_toplevel.configure(width, height, states)
            WaylandMessageWriter tlConfig(toplevelId, 0);
            tlConfig.putInt32(scaledWidth());
            tlConfig.putInt32(scaledHeight());
            uint32_t states[] = {1, 4}; // XDG_TOPLEVEL_STATE_MAXIMIZED (1), XDG_TOPLEVEL_STATE_ACTIVATED (4)
            tlConfig.putArray(states, sizeof(states));
            sendPacket(client.fd, tlConfig);

            // Send xdg_surface.configure(serial)
            uint32_t serial = nextSerial();
            xs.lastConfigureSerial = serial;
            WaylandMessageWriter surfConfig(xs.id, 0);
            surfConfig.putUint32(serial);
            sendPacket(client.fd, surfConfig);
        } else if (opcode == 2) {
            // xdg_surface.get_popup(new_id, parent, positioner)
            uint32_t popupId = reader.readUint32();
            XdgPopup xp;
            xp.id = popupId;
            xp.surfaceId = xs.surfaceId;
            client.xdgPopups[popupId] = xp;
            xs.popupId = popupId;

            WaylandMessageWriter popConfig(popupId, 0);
            popConfig.putInt32(0);
            popConfig.putInt32(0);
            popConfig.putInt32(m_width);
            popConfig.putInt32(m_height);
            sendPacket(client.fd, popConfig);

            uint32_t serial = nextSerial();
            xs.lastConfigureSerial = serial;
            WaylandMessageWriter surfConfig(xs.id, 0);
            surfConfig.putUint32(serial);
            sendPacket(client.fd, surfConfig);
        } else if (opcode == 3) {
            // xdg_surface.set_window_geometry
        } else if (opcode == 4) {
            // xdg_surface.ack_configure(serial)
            xs.configured = true;
        }
        return;
    }

    // 11. xdg_toplevel requests
    auto tlIt = client.xdgToplevels.find(objId);
    if (tlIt != client.xdgToplevels.end()) {
        if (opcode == 0) {
            client.xdgToplevels.erase(tlIt);
        } else if (opcode == 2) {
            tlIt->second.title = reader.readString();
        } else if (opcode == 3) {
            tlIt->second.appId = reader.readString();
        }
        return;
    }

    // 12. xdg_popup requests
    auto popIt = client.xdgPopups.find(objId);
    if (popIt != client.xdgPopups.end()) {
        if (opcode == 0) {
            client.xdgPopups.erase(popIt);
        }
        return;
    }

    // 13. wl_subcompositor requests
    if (client.subcompositorId > 0 && objId == client.subcompositorId) {
        if (opcode == 0) {
            client.subcompositorId = 0;
        } else if (opcode == 1) {
            // get_subsurface(new_id, surface, parent)
            uint32_t newId = reader.readUint32();
            uint32_t surfId = reader.readUint32();
            uint32_t parentId = reader.readUint32();
            Subsurface sub;
            sub.id = newId;
            sub.surfaceId = surfId;
            sub.parentId = parentId;
            client.subsurfaces[newId] = sub;
        }
        return;
    }

    auto subIt = client.subsurfaces.find(objId);
    if (subIt != client.subsurfaces.end()) {
        if (opcode == 0) {
            client.subsurfaces.erase(subIt);
        }
        return;
    }

    // 14. wl_data_device_manager / wl_data_source / wl_data_device / wl_data_offer (TASK-031)
    if (client.dataDeviceManagerId > 0 && objId == client.dataDeviceManagerId) {
        if (opcode == 0) {
            // create_data_source(id)
            uint32_t newId = reader.readUint32();
            client.dataSources.insert(newId);
            client.dataSourceMimes[newId].clear();
        } else if (opcode == 1) {
            // get_data_device(id, seat)
            uint32_t newId = reader.readUint32();
            (void)reader.readUint32(); // seat
            client.dataDevices.insert(newId);
            std::string curMime;
            std::vector<uint8_t> curBytes;
            {
                std::lock_guard<std::mutex> cbLock(m_clipboardMutex);
                curMime = m_clipboardMime;
                curBytes = m_clipboardBytes;
            }
            if (!curMime.empty() && !curBytes.empty()) {
                uint32_t offerId = 0xFF000000u | (m_nextOfferId++ & 0x00FFFFFFu);
                client.dataOffers.insert(offerId);
                WaylandMessageWriter offerEv(newId, 0); // wl_data_device.data_offer
                offerEv.putUint32(offerId);
                sendPacket(client.fd, offerEv);

                const bool isText = curMime.rfind("text/", 0) == 0 || curMime == "UTF8_STRING";
                if (isText) {
                    const char* mimes[] = {"text/plain;charset=utf-8", "UTF8_STRING", "text/plain"};
                    for (const char* m : mimes) {
                        WaylandMessageWriter mEv(offerId, 0); // wl_data_offer.offer
                        mEv.putString(m);
                        sendPacket(client.fd, mEv);
                    }
                } else {
                    WaylandMessageWriter mEv(offerId, 0);
                    mEv.putString(curMime);
                    sendPacket(client.fd, mEv);
                }

                WaylandMessageWriter selEv(newId, 5); // wl_data_device.selection
                selEv.putUint32(offerId);
                sendPacket(client.fd, selEv);
            }
        }
        return;
    }

    if (client.dataSources.count(objId) > 0) {
        if (opcode == 0) {
            // wl_data_source.offer(mime_type)
            std::string mime = reader.readString();
            if (!mime.empty()) {
                client.dataSourceMimes[objId].push_back(mime);
            }
        } else if (opcode == 1) {
            // wl_data_source.destroy
            client.dataSources.erase(objId);
            client.dataSourceMimes.erase(objId);
            if (m_activeDataSourceClientFd == client.fd && m_activeDataSourceId == objId) {
                m_activeDataSourceClientFd = -1;
                m_activeDataSourceId = 0;
            }
        }
        return;
    }

    if (client.dataDevices.count(objId) > 0) {
        if (opcode == 1) {
            // wl_data_device.set_selection(source, serial)
            uint32_t sourceId = reader.readUint32();
            (void)reader.readUint32(); // serial
            if (m_activeDataSourceId != 0 &&
                (m_activeDataSourceClientFd != client.fd || m_activeDataSourceId != sourceId)) {
                if (m_activeDataSourceClientFd >= 0) {
                    WaylandMessageWriter cancelEv(m_activeDataSourceId, 2); // wl_data_source.cancelled
                    sendPacket(m_activeDataSourceClientFd, cancelEv);
                }
            }
            if (sourceId == 0) {
                // TASK-064 (P1): the guest gave up its selection
                // (wl_data_device.set_selection(NULL)). Reset ONLY the active-source
                // tracking here — the shared clipboard state is intentionally
                // preserved. Wiping m_clipboardMime/m_clipboardBytes used to leave the
                // state half-clear: the dirty flag stayed false (Android was never
                // told about the clear), broadcastClipboardOfferLocked early-returned
                // on the empty mime (no offer to any new client until the next
                // setHostClipboard), and a host clipboard JUST PUSHED from Android was
                // destroyed by an unrelated guest clear. The bridge treats the
                // clipboard as a "last content" cache; a NULL selection from one guest
                // app must not purge it. (Mirroring a real clear to Android would need
                // ClipboardManager.clearPrimaryClip() — API 33 > minSdk 29 — deferred.)
                m_activeDataSourceClientFd = -1;
                m_activeDataSourceId = 0;
                return;
            }
            m_activeDataSourceClientFd = client.fd;
            m_activeDataSourceId = sourceId;

            const auto& mimes = client.dataSourceMimes[sourceId];
            const char* preferred[] = {
                "text/plain;charset=utf-8", "UTF8_STRING", "text/plain", "image/png", "image/jpeg"
            };
            std::string chosenMime;
            for (const char* pref : preferred) {
                for (const auto& m : mimes) {
                    if (m == pref) { chosenMime = m; break; }
                }
                if (!chosenMime.empty()) break;
            }
            if (chosenMime.empty()) return;

            int pipeFds[2] = {-1, -1};
            if (pipe2(pipeFds, O_CLOEXEC) != 0) return;

            WaylandMessageWriter sendEv(sourceId, 1); // wl_data_source.send(mime, fd)
            sendEv.putString(chosenMime);
            sendPacketWithFd(client.fd, sendEv, pipeFds[1]);
            close(pipeFds[1]);

            int readFd = pipeFds[0];
            int originFd = client.fd;
            const size_t maxBytes = (chosenMime.rfind("image/", 0) == 0) ? (16u * 1024u * 1024u) : (1024u * 1024u);
            std::thread([this, readFd, chosenMime, maxBytes, originFd]() {
                std::vector<uint8_t> data;
                uint8_t buf[8192];
                struct pollfd pfd{readFd, POLLIN, 0};
                while (data.size() < maxBytes) {
                    int pr = poll(&pfd, 1, 2000);
                    if (pr <= 0) break;
                    ssize_t n = read(readFd, buf, std::min(sizeof(buf), maxBytes - data.size()));
                    if (n > 0) {
                        data.insert(data.end(), buf, buf + n);
                    } else {
                        break;
                    }
                }
                close(readFd);
                if (!data.empty()) {
                    {
                        std::lock_guard<std::mutex> cbLock(m_clipboardMutex);
                        m_clipboardMime = chosenMime;
                        m_clipboardBytes = std::move(data);
                        m_clipboardDirtyForHost = true;
                    }
                    std::lock_guard<std::recursive_mutex> srvLock(m_mutex);
                    broadcastClipboardOfferLocked(originFd);
                }
            }).detach();
        } else if (opcode == 2) {
            // wl_data_device.release
            client.dataDevices.erase(objId);
        }
        return;
    }

    if (client.dataOffers.count(objId) > 0) {
        if (opcode == 1) {
            // wl_data_offer.receive(mime_type, fd)
            (void)reader.readString();
            int fd = client.pendingFd;
            client.pendingFd = -1;
            if (fd >= 0) {
                std::vector<uint8_t> copyBytes;
                {
                    std::lock_guard<std::mutex> cbLock(m_clipboardMutex);
                    copyBytes = m_clipboardBytes;
                }
                std::thread([fd, bytes = std::move(copyBytes)]() {
                    size_t off = 0;
                    while (off < bytes.size()) {
                        ssize_t n = send(fd, bytes.data() + off, bytes.size() - off, MSG_NOSIGNAL);
                        if (n <= 0) {
                            // Fallback for pipes (send() returns ENOTSOCK on pipe fds)
                            if (n < 0 && errno == ENOTSOCK) {
                                n = write(fd, bytes.data() + off, bytes.size() - off);
                            }
                            if (n <= 0) break;
                        }
                        off += static_cast<size_t>(n);
                    }
                    close(fd);
                }).detach();
            }
        } else if (opcode == 2) {
            // wl_data_offer.destroy
            client.dataOffers.erase(objId);
        }
        return;
    }

    // 15. zxdg_decoration_manager_v1 requests
    if (client.decorationManagerId > 0 && objId == client.decorationManagerId) {
        if (opcode == 0) {
            client.decorationManagerId = 0;
        } else if (opcode == 1) {
            uint32_t newId = reader.readUint32();
            uint32_t tlId = reader.readUint32();
            ToplevelDecoration dec;
            dec.id = newId;
            dec.toplevelId = tlId;
            dec.mode = 1; // client-side decoration
            client.decorations[newId] = dec;

            WaylandMessageWriter decCfg(newId, 0); // configure(mode = 1)
            decCfg.putUint32(1);
            sendPacket(client.fd, decCfg);
        }
        return;
    }

    auto decIt = client.decorations.find(objId);
    if (decIt != client.decorations.end()) {
        if (opcode == 0) {
            client.decorations.erase(decIt);
        } else if (opcode == 1) {
            uint32_t mode = reader.readUint32();
            decIt->second.mode = mode;
            WaylandMessageWriter decCfg(objId, 0);
            decCfg.putUint32(mode);
            sendPacket(client.fd, decCfg);
        } else if (opcode == 2) {
            decIt->second.mode = 1;
            WaylandMessageWriter decCfg(objId, 0);
            decCfg.putUint32(1);
            sendPacket(client.fd, decCfg);
        }
        return;
    }

    // 16. wp_single_pixel_buffer_manager_v1 requests
    if (client.singlePixelBufferManagerId > 0 && objId == client.singlePixelBufferManagerId) {
        if (opcode == 0) {
            client.singlePixelBufferManagerId = 0;
        } else if (opcode == 1) {
            // create_u32_rgba_buffer(new_id id, uint r, uint g, uint b, uint a)
            uint32_t bufId = reader.readUint32();
            uint32_t r = reader.readUint32();
            uint32_t g = reader.readUint32();
            uint32_t b = reader.readUint32();
            uint32_t a = reader.readUint32();

            auto storage = std::make_shared<ShmPoolStorage>();
            storage->size = 4;
            storage->localData.resize(4);
            uint8_t pr = static_cast<uint8_t>(r >> 24);
            uint8_t pg = static_cast<uint8_t>(g >> 24);
            uint8_t pb = static_cast<uint8_t>(b >> 24);
            uint8_t pa = static_cast<uint8_t>(a >> 24);
            storage->localData[0] = pb;
            storage->localData[1] = pg;
            storage->localData[2] = pr;
            storage->localData[3] = pa;
            storage->mappedData = storage->localData.data();

            ShmBuffer buf;
            buf.bufferId = bufId;
            buf.storage = storage;
            buf.offset = 0;
            buf.width = 1;
            buf.height = 1;
            buf.stride = 4;
            buf.format = 0; // ARGB8888
            client.buffers[bufId] = buf;
        }
        return;
    }

    // 17. wp_viewporter requests
    if (client.viewporterId > 0 && objId == client.viewporterId) {
        if (opcode == 0) {
            client.viewporterId = 0;
        } else if (opcode == 1) {
            // get_viewport(new_id id, surface)
            uint32_t vpId = reader.readUint32();
            [[maybe_unused]] uint32_t sId = reader.readUint32();
            client.viewports.insert(vpId);
        }
        return;
    }

    if (client.viewports.find(objId) != client.viewports.end()) {
        if (opcode == 0) {
            client.viewports.erase(objId);
        }
        return;
    }

    // 18. zwp_pointer_constraints_v1 requests
    if (client.pointerConstraintsId > 0 && objId == client.pointerConstraintsId) {
        if (opcode == 0) {
            client.pointerConstraintsId = 0;
        } else if (opcode == 1) {
            // lock_pointer(new_id id, surface, seat, region, lifetime)
            uint32_t lockId = reader.readUint32();
            client.lockedPointers.insert(lockId);
            WaylandMessageWriter lk(lockId, 0); // locked event
            sendPacket(client.fd, lk);
        } else if (opcode == 2) {
            // confine_pointer(new_id id, surface, seat, region, lifetime)
            uint32_t confId = reader.readUint32();
            client.confinedPointers.insert(confId);
            WaylandMessageWriter cf(confId, 0); // confined event
            sendPacket(client.fd, cf);
        }
        return;
    }

    if (client.lockedPointers.find(objId) != client.lockedPointers.end()) {
        if (opcode == 0) {
            client.lockedPointers.erase(objId);
        }
        return;
    }

    if (client.confinedPointers.find(objId) != client.confinedPointers.end()) {
        if (opcode == 0) {
            client.confinedPointers.erase(objId);
        }
        return;
    }

    // 19. wp_presentation requests
    if (client.presentationId > 0 && objId == client.presentationId) {
        if (opcode == 0) {
            client.presentationId = 0;
        } else if (opcode == 1) {
            // feedback(surface, callback_id)
            uint32_t surfaceId = reader.readUint32();
            uint32_t cbId = reader.readUint32();
            auto sIt = client.surfaces.find(surfaceId);
            if (sIt != client.surfaces.end()) {
                sIt->second.presentationFeedbacks.push_back(cbId);
            } else {
                struct timespec ts;
                clock_gettime(CLOCK_MONOTONIC, &ts);
                uint32_t tv_sec_hi = static_cast<uint32_t>(static_cast<uint64_t>(ts.tv_sec) >> 32);
                uint32_t tv_sec_lo = static_cast<uint32_t>(ts.tv_sec & 0xFFFFFFFF);
                uint32_t tv_nsec = static_cast<uint32_t>(ts.tv_nsec);
                uint32_t refresh_nsec = 1000000000 / 144;

                WaylandMessageWriter p(cbId, 1);
                p.putUint32(tv_sec_hi);
                p.putUint32(tv_sec_lo);
                p.putUint32(tv_nsec);
                p.putUint32(refresh_nsec);
                p.putUint32(0);
                p.putUint32(static_cast<uint32_t>(m_frameCount));
                p.putUint32(0x1);
                sendPacket(client.fd, p);
            }
        }
        return;
    }

    // 20. xdg_toplevel_icon_manager_v1 & zwp_keyboard_shortcuts_inhibit_manager_v1
    if (client.toplevelIconManagerId > 0 && objId == client.toplevelIconManagerId) {
        if (opcode == 0) {
            client.toplevelIconManagerId = 0;
        }
        return;
    }

    if (client.shortcutsInhibitManagerId > 0 && objId == client.shortcutsInhibitManagerId) {
        if (opcode == 0) {
            client.shortcutsInhibitManagerId = 0;
        }
        return;
    }
}

void WaylandSurfaceServer::broadcastClipboardOfferLocked(int excludeClientFd) {
    std::string curMime;
    std::vector<uint8_t> curBytes;
    {
        std::lock_guard<std::mutex> cbLock(m_clipboardMutex);
        curMime = m_clipboardMime;
        curBytes = m_clipboardBytes;
    }
    if (curMime.empty() || curBytes.empty()) return;

    const bool isText = curMime.rfind("text/", 0) == 0 || curMime == "UTF8_STRING";
    for (auto& kv : m_clients) {
        WaylandClient& c = kv.second;
        if (c.fd < 0 || c.fd == excludeClientFd) continue;
        for (uint32_t devId : c.dataDevices) {
            uint32_t offerId = 0xFF000000u | (m_nextOfferId++ & 0x00FFFFFFu);
            c.dataOffers.insert(offerId);

            WaylandMessageWriter offerEv(devId, 0); // wl_data_device.data_offer
            offerEv.putUint32(offerId);
            sendPacket(c.fd, offerEv);

            if (isText) {
                const char* mimes[] = {"text/plain;charset=utf-8", "UTF8_STRING", "text/plain"};
                for (const char* m : mimes) {
                    WaylandMessageWriter mEv(offerId, 0); // wl_data_offer.offer
                    mEv.putString(m);
                    sendPacket(c.fd, mEv);
                }
            } else {
                WaylandMessageWriter mEv(offerId, 0);
                mEv.putString(curMime);
                sendPacket(c.fd, mEv);
            }

            WaylandMessageWriter selEv(devId, 5); // wl_data_device.selection
            selEv.putUint32(offerId);
            sendPacket(c.fd, selEv);
        }
    }
}

void WaylandSurfaceServer::setHostClipboard(const std::string& mime, const std::vector<uint8_t>& data) {
    bool unchanged = false;
    {
        std::lock_guard<std::mutex> cbLock(m_clipboardMutex);
        unchanged = (mime == m_clipboardMime && data == m_clipboardBytes);
        if (!unchanged) {
            m_clipboardMime = mime;
            m_clipboardBytes = data;
            m_clipboardDirtyForHost = false;
        }
    }
    if (!unchanged) {
        std::lock_guard<std::recursive_mutex> srvLock(m_mutex);
        broadcastClipboardOfferLocked(-1);
    }
    // TASK-064: always notify the relay, even when the server-side state is unchanged.
    // The relay push is idempotent (it re-sets the Hyprland selection) and is the only
    // way the guest re-receives the host clipboard after an app switch — the Kotlin
    // side force re-pushes identical text on window-focus gain / lifecycle resume.
    // Early-returning here used to silently strand the guest with a stale/empty
    // selection. Log line doubles as the host->guest liveness marker in logcat.
    LOGI("Clipboard: setHostClipboard from Android (mime=%s, %zu bytes, unchanged=%d)",
         mime.c_str(), data.size(), unchanged ? 1 : 0);
    m_clipboardRelay.notifyHostClipboard(mime, data);
}

void WaylandSurfaceServer::onGuestClipboardData(const std::string& mime, const std::vector<uint8_t>& data) {
    {
        std::lock_guard<std::mutex> cbLock(m_clipboardMutex);
        if (data == m_clipboardBytes) {
            return;
        }
        m_clipboardMime = mime;
        m_clipboardBytes = data;
        m_clipboardDirtyForHost = true;
        // TASK-064: liveness marker for the guest->host direction (the relay observed a
        // real Hyprland selection change and handed the data over).
        LOGI("Clipboard: guest selection received from relay (mime=%s, %zu bytes)",
             mime.c_str(), data.size());
    }
    std::lock_guard<std::recursive_mutex> srvLock(m_mutex);
    broadcastClipboardOfferLocked(-1);
}

bool WaylandSurfaceServer::pollGuestClipboard(std::string& outMime, std::vector<uint8_t>& outData) {
    std::lock_guard<std::mutex> cbLock(m_clipboardMutex);
    if (!m_clipboardDirtyForHost) return false;
    m_clipboardDirtyForHost = false;
    outMime = m_clipboardMime;
    outData = m_clipboardBytes;
    return true;
}

