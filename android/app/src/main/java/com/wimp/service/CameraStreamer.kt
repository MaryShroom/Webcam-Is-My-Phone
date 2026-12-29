package com.wimp.service

import android.annotation.SuppressLint
import android.content.Context
import android.hardware.camera2.*
import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaFormat
import android.net.LocalSocket
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.HandlerThread
import android.util.Log
import android.view.Surface
import java.io.BufferedOutputStream
import java.io.DataInputStream
import java.io.DataOutputStream
import java.io.EOFException
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicReference

class CameraStreamer(
    private val context: Context,
    private val socket: LocalSocket,
    private val width: Int = 1280,
    private val height: Int = 720,
    private val fps: Int = 30,
    private var bitrateBps: Int = 4_000_000
) {
    private val tag = "WimpCam"
    private val running = AtomicBoolean(false)

    private val camThread = HandlerThread("wimp-cam").apply { start() }
    private val camHandler = Handler(camThread.looper)

    private var encoder: MediaCodec? = null
    private var encoderSurface: Surface? = null
    private var cameraDevice: CameraDevice? = null
    private var captureSession: CameraCaptureSession? = null

    private val csdCache = AtomicReference<ByteArray?>(null)
    private var controlReaderThread: Thread? = null
    private var drainThread: Thread? = null

    private val camLock = Any()
    private var backCameraIds: List<String> = emptyList()
    private var frontCameraId: String? = null
    private var backCameraIndex: Int = 0
    private var activeCameraId: String? = null

    @Volatile private var lensFacing: Int = CameraCharacteristics.LENS_FACING_BACK
    @Volatile private var torchEnabled = false
    @Volatile private var afLocked = false
    @Volatile private var zoomRatio = 1.0f
    @Volatile private var manualIso: Int? = null
    @Volatile private var exposureCompensation: Int = 0
    @Volatile private var activeCameraLabel: String = "back:0"

    private companion object {
        const val MSG_SPS_PPS = 3
        const val MSG_IDR = 4
        const val MSG_P_FRAME = 5
        const val MSG_CTRL = 6
    }

    fun start() {
        if (!running.compareAndSet(false, true)) return

        val format = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC, width, height).apply {
            setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface)
            setInteger(MediaFormat.KEY_BIT_RATE, bitrateBps)
            setInteger(MediaFormat.KEY_BITRATE_MODE, MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_CBR)
            setInteger(MediaFormat.KEY_FRAME_RATE, fps)
            setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 1)
        }

        fun configureEncoder(baseFormat: MediaFormat): MediaCodec? {
            val codec = MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_VIDEO_AVC)
            val lowLatencyFormat = MediaFormat(baseFormat).apply {
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                    setInteger(MediaFormat.KEY_LOW_LATENCY, 1)
                }
            }
            return try {
                codec.configure(lowLatencyFormat, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
                codec
            } catch (t: Throwable) {
                Log.w(tag, "low-latency configure failed, retrying without it: ${t.message}")
                codec.reset()
                try {
                    codec.configure(baseFormat, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
                    codec
                } catch (t2: Throwable) {
                    Log.e(tag, "encoder configure failed", t2)
                    codec.release()
                    null
                }
            }
        }

        val codec = configureEncoder(format) ?: run {
            stop()
            return
        }

        val inputSurface = codec.createInputSurface()
        codec.start()

        encoder = codec
        encoderSurface = inputSurface

        Log.i(tag, "started encoder ${width}x${height}@${fps}bps=$bitrateBps")

        startControlReader()
        startEncoderDrain()
        openCamera(lensFacing)
    }

    fun join() {
        drainThread?.join()
        controlReaderThread?.join()
    }

    fun stop() {
        if (!running.compareAndSet(true, false)) return
        try { captureSession?.close() } catch (_: Throwable) {}
        try { cameraDevice?.close() } catch (_: Throwable) {}
        runCatching { socket.close() }

        controlReaderThread?.interrupt()
        drainThread?.interrupt()
        runCatching { controlReaderThread?.join(500) }
        runCatching { drainThread?.join(500) }

        try { encoder?.stop() } catch (_: Throwable) {}
        try { encoder?.release() } catch (_: Throwable) {}
        encoder = null
        encoderSurface?.release()
        encoderSurface = null
        camThread.quitSafely()
    }

    fun applyControlCommand(line: String) {
        val parts = line.trim().split(":", limit = 2)
        if (parts.size != 2) return
        val key = parts[0].uppercase()
        val value = parts[1].trim()

        when (key) {
            "BITRATE" -> {
                value.toIntOrNull()?.coerceIn(500_000, 25_000_000)?.let { bps ->
                    bitrateBps = bps
                    encoder?.setParameters(Bundle().apply {
                        putInt(MediaCodec.PARAMETER_KEY_VIDEO_BITRATE, bps)
                    })
                }
            }
            "TORCH" -> {
                torchEnabled = value == "1" || value.equals("true", true)
                reissueRequest()
            }
            "AF_LOCK" -> {
                afLocked = value == "1" || value.equals("true", true)
                reissueRequest()
            }
            "ZOOM" -> {
                value.toFloatOrNull()?.let { z ->
                    zoomRatio = z.coerceAtLeast(1.0f)
                    reissueRequest()
                }
            }
            "ISO" -> {
                val iso = value.toIntOrNull()
                manualIso = if (iso == null || iso <= 0) null else iso
                reissueRequest()
            }
            "EXPOSURE" -> {
                value.toFloatOrNull()?.let { ev ->
                    exposureCompensation = ev.toInt()
                    reissueRequest()
                }
            }
            "CAM_SWITCH" -> {
                val mgr = context.getSystemService(Context.CAMERA_SERVICE) as CameraManager
                val idList = safeCameraIdList(mgr)
                val shouldReopen = synchronized(camLock) {
                    refreshCameraListLocked(mgr, idList)
                    when (value.lowercase()) {
                        "front" -> {
                            val front = frontCameraId ?: return@synchronized false
                            lensFacing = CameraCharacteristics.LENS_FACING_FRONT
                            activeCameraId = front
                            activeCameraLabel = "front"
                            true
                        }
                        "back", "back_0" -> {
                            if (backCameraIds.isEmpty()) return@synchronized false
                            lensFacing = CameraCharacteristics.LENS_FACING_BACK
                            backCameraIndex = 0
                            activeCameraId = backCameraIds[0]
                            activeCameraLabel = "back:0"
                            true
                        }
                        "back_next", "cycle_back" -> {
                            if (backCameraIds.isEmpty()) return@synchronized false
                            lensFacing = CameraCharacteristics.LENS_FACING_BACK
                            backCameraIndex = (backCameraIndex + 1) % backCameraIds.size
                            activeCameraId = backCameraIds[backCameraIndex]
                            activeCameraLabel = "back:$backCameraIndex"
                            true
                        }
                        "toggle" -> {
                            if (lensFacing == CameraCharacteristics.LENS_FACING_BACK) {
                                val front = frontCameraId ?: return@synchronized false
                                lensFacing = CameraCharacteristics.LENS_FACING_FRONT
                                activeCameraId = front
                                activeCameraLabel = "front"
                                true
                            } else {
                                if (backCameraIds.isEmpty()) return@synchronized false
                                lensFacing = CameraCharacteristics.LENS_FACING_BACK
                                activeCameraId = backCameraIds[backCameraIndex]
                                activeCameraLabel = "back:$backCameraIndex"
                                true
                            }
                        }
                        else -> {
                            if (value.startsWith("id:", ignoreCase = true)) {
                                val targetId = value.substringAfter(":")
                                if (targetId !in idList) return@synchronized false
                                activeCameraId = targetId
                                activeCameraLabel = "id:$targetId"
                                true
                            } else {
                                false
                            }
                        }
                    }
                }
                if (shouldReopen) {
                    camHandler.post { reopenCamera() }
                }
            }
        }
    }

    @SuppressLint("MissingPermission")
    private fun openCamera(facing: Int) {
        if (!running.get()) return
        val mgr = context.getSystemService(Context.CAMERA_SERVICE) as CameraManager
        val idList = safeCameraIdList(mgr)
        val cameraId = synchronized(camLock) {
            refreshCameraListLocked(mgr, idList)
            val chosen = activeCameraId?.takeIf { it in idList } ?: run {
                if (facing == CameraCharacteristics.LENS_FACING_FRONT) {
                    frontCameraId
                } else {
                    backCameraIds.getOrNull(backCameraIndex)
                } ?: idList.firstOrNull()
            }
            activeCameraId = chosen
            chosen
        }

        if (cameraId == null) {
            Log.w(tag, "no camera IDs available yet; retrying openCamera(facing=$facing)")
            if (running.get()) {
                camHandler.postDelayed({ openCamera(facing) }, 500L)
            }
            return
        }

        mgr.openCamera(cameraId, object : CameraDevice.StateCallback() {
            override fun onOpened(device: CameraDevice) {
                cameraDevice = device
                createSession(device)
            }
            override fun onDisconnected(device: CameraDevice) {
                device.close()
                stop()
            }
            override fun onError(device: CameraDevice, error: Int) {
                Log.e(tag, "CameraDevice id=$cameraId error=$error")
                device.close()
                // Fallback if a secondary/physical back camera ID is rejected by the HAL.
                if (facing == CameraCharacteristics.LENS_FACING_BACK) {
                    val fallbackId = synchronized(camLock) {
                        activeCameraId = null
                        backCameraIds.firstOrNull { it != cameraId }
                    }
                    if (fallbackId != null) {
                        synchronized(camLock) { activeCameraId = fallbackId }
                        camHandler.post { openCamera(facing) }
                        return
                    }
                }
                stop()
            }
        }, camHandler)
    }

    private fun reopenCamera() {
        try { captureSession?.close() } catch (_: Throwable) {}
        try { cameraDevice?.close() } catch (_: Throwable) {}
        // Force fresh SPS/PPS + IDR after lens switch.
        encoder?.setParameters(Bundle().apply { putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0) })
        openCamera(lensFacing)
    }

    @Suppress("DEPRECATION")
    private fun createSession(device: CameraDevice) {
        val surface = encoderSurface ?: return
        val requestBuilder = device.createCaptureRequest(CameraDevice.TEMPLATE_RECORD).apply {
            addTarget(surface)
        }
        applyControlsToBuilder(requestBuilder)

        device.createCaptureSession(listOf(surface), object : CameraCaptureSession.StateCallback() {
            override fun onConfigured(session: CameraCaptureSession) {
                captureSession = session
                session.setRepeatingRequest(requestBuilder.build(), null, camHandler)
            }
            override fun onConfigureFailed(session: CameraCaptureSession) {
                Log.e(tag, "CaptureSession configure failed")
            }
        }, camHandler)
    }

    private fun reissueRequest() {
        val device = cameraDevice ?: return
        val session = captureSession ?: return
        val surface = encoderSurface ?: return
        camHandler.post {
            val builder = device.createCaptureRequest(CameraDevice.TEMPLATE_RECORD).apply {
                addTarget(surface)
            }
            applyControlsToBuilder(builder)
            try {
                session.setRepeatingRequest(builder.build(), null, camHandler)
            } catch (t: Throwable) {
                Log.w(tag, "setRepeatingRequest failed: ${t.message}")
            }
        }
    }

    private fun applyControlsToBuilder(builder: CaptureRequest.Builder) {
        builder.set(
            CaptureRequest.FLASH_MODE,
            if (torchEnabled) CaptureRequest.FLASH_MODE_TORCH else CaptureRequest.FLASH_MODE_OFF
        )

        val iso = manualIso
        if (iso != null) {
            builder.set(CaptureRequest.CONTROL_MODE, CaptureRequest.CONTROL_MODE_OFF)
            builder.set(CaptureRequest.SENSOR_SENSITIVITY, iso)
        } else {
            builder.set(CaptureRequest.CONTROL_MODE, CaptureRequest.CONTROL_MODE_AUTO)
            builder.set(CaptureRequest.CONTROL_AE_EXPOSURE_COMPENSATION, exposureCompensation)
        }

        if (afLocked) {
            builder.set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_OFF)
        } else {
            builder.set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO)
        }

        builder.set(CaptureRequest.CONTROL_ZOOM_RATIO, zoomRatio)
    }

    private fun startEncoderDrain() {
        drainThread = Thread({
            val out = DataOutputStream(BufferedOutputStream(socket.outputStream, 256 * 1024))
            val info = MediaCodec.BufferInfo()
            var sentInitialCsd = false
            var frameCount = 0

            while (running.get()) {
                val codec = encoder ?: break
                val idx = try {
                    codec.dequeueOutputBuffer(info, 50_000)
                } catch (_: Throwable) {
                    break
                }

                when {
                    idx == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED -> {
                        val csd = buildAnnexBCsd(codec.outputFormat)
                        if (csd != null) {
                            csdCache.set(csd)
                            Log.i(tag, "output format changed, csd=${csd.size}B")
                            try {
                                writeMcamPacket(out, msgType = MSG_SPS_PPS, flags = 0, ptsUs = 0L, payload = csd)
                                sentInitialCsd = true
                            } catch (e: Exception) {
                                Log.w(tag, "write CSD failed: ${e.message}")
                                break
                            }
                        }
                    }
                    idx >= 0 -> {
                        val buf: ByteBuffer? = codec.getOutputBuffer(idx)
                        if (buf != null && info.size > 0) {
                            buf.position(info.offset)
                            buf.limit(info.offset + info.size)
                            val payload = ByteArray(info.size)
                            buf.get(payload)
                            val isConfig = (info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0
                            val isKey = (info.flags and MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0

                            try {
                                if (isConfig) {
                                    csdCache.set(payload)
                                    writeMcamPacket(out, msgType = MSG_SPS_PPS, flags = info.flags, ptsUs = info.presentationTimeUs, payload = payload)
                                    sentInitialCsd = true
                                } else {
                                    if (isKey && !sentInitialCsd) {
                                        csdCache.get()?.let { csd ->
                                            writeMcamPacket(out, msgType = MSG_SPS_PPS, flags = 0, ptsUs = info.presentationTimeUs, payload = csd)
                                            sentInitialCsd = true
                                        }
                                    }
                                    val msgType = if (isKey) MSG_IDR else MSG_P_FRAME
                                    writeMcamPacket(out, msgType = msgType, flags = info.flags, ptsUs = info.presentationTimeUs, payload = payload)
                                    frameCount++
                                    if (frameCount % 30 == 1) {
                                        Log.d(tag, "tx frame#$frameCount type=$msgType size=${info.size} flags=${info.flags}")
                                    }
                                }
                            } catch (e: Exception) {
                                Log.w(tag, "drain write failed: ${e.message}")
                                codec.releaseOutputBuffer(idx, false)
                                break
                            }
                        }
                        codec.releaseOutputBuffer(idx, false)
                    }
                }
            }
            stop()
        }, "wimp-encoder-drain").apply { start() }
    }

    private fun startControlReader() {
        controlReaderThread = Thread({
            val input = DataInputStream(socket.inputStream)
            val hdr = ByteArray(24)
            while (running.get()) {
                try {
                    input.readFully(hdr)
                } catch (_: EOFException) {
                    break
                } catch (_: Throwable) {
                    break
                }

                val buf = ByteBuffer.wrap(hdr).order(ByteOrder.BIG_ENDIAN)
                val m0 = buf.get().toInt().toChar()
                val m1 = buf.get().toInt().toChar()
                val m2 = buf.get().toInt().toChar()
                val m3 = buf.get().toInt().toChar()
                if (m0 != 'M' || m1 != 'C' || m2 != 'A' || m3 != 'M') break

                val msgType = buf.short.toInt() and 0xFFFF
                val flags = buf.int
                val ptsUs = buf.long
                val len = buf.int
                val reserved = buf.short
                @Suppress("UNUSED_VARIABLE") val unused = flags to (ptsUs to reserved)

                if (len < 0 || len > 65536) break
                val body = ByteArray(len)
                try {
                    if (len > 0) input.readFully(body)
                } catch (_: Throwable) {
                    break
                }

                if (msgType == MSG_CTRL) {
                    applyControlCommand(String(body, Charsets.UTF_8))
                }
            }
            stop()
        }, "wimp-ctrl-reader").apply { start() }
    }

    private fun buildAnnexBCsd(format: MediaFormat): ByteArray? {
        val csd0 = format.getByteBuffer("csd-0") ?: return null
        val csd1 = format.getByteBuffer("csd-1")
        val out = java.io.ByteArrayOutputStream()
        appendBuffer(out, csd0)
        if (csd1 != null) appendBuffer(out, csd1)
        return if (out.size() > 0) out.toByteArray() else null
    }

    private fun appendBuffer(out: java.io.ByteArrayOutputStream, buf: ByteBuffer) {
        val copy = buf.duplicate()
        val bytes = ByteArray(copy.remaining())
        copy.get(bytes)
        out.write(bytes)
    }

    private fun writeMcamPacket(
        out: DataOutputStream,
        msgType: Int,
        flags: Int,
        ptsUs: Long,
        payload: ByteArray
    ) {
        val header = ByteBuffer.allocate(24).order(ByteOrder.BIG_ENDIAN).apply {
            put('M'.code.toByte())
            put('C'.code.toByte())
            put('A'.code.toByte())
            put('M'.code.toByte())
            putShort(msgType.toShort())
            putInt(flags)
            putLong(ptsUs)
            putInt(payload.size)
            putShort(0)
        }.array()
        out.write(header)
        out.write(payload)
        out.flush()
    }

    private fun refreshCameraListLocked(mgr: CameraManager, ids: List<String>) {
        val backs = ids.filter { id ->
            runCatching {
                mgr.getCameraCharacteristics(id).get(CameraCharacteristics.LENS_FACING) ==
                    CameraCharacteristics.LENS_FACING_BACK
            }.getOrDefault(false)
        }

        backCameraIds = backs
        frontCameraId = ids.firstOrNull { id ->
            runCatching {
                mgr.getCameraCharacteristics(id).get(CameraCharacteristics.LENS_FACING) ==
                    CameraCharacteristics.LENS_FACING_FRONT
            }.getOrDefault(false)
        }
        if (backCameraIndex >= backCameraIds.size) {
            backCameraIndex = 0
        }
    }

    fun toggleFrontBack() {
        val mgr = context.getSystemService(Context.CAMERA_SERVICE) as CameraManager
        val idList = safeCameraIdList(mgr)
        val shouldReopen = synchronized(camLock) {
            refreshCameraListLocked(mgr, idList)
            if (lensFacing == CameraCharacteristics.LENS_FACING_BACK) {
                val front = frontCameraId ?: return@synchronized false
                lensFacing = CameraCharacteristics.LENS_FACING_FRONT
                activeCameraId = front
                activeCameraLabel = "front"
                true
            } else {
                if (backCameraIds.isEmpty()) return@synchronized false
                lensFacing = CameraCharacteristics.LENS_FACING_BACK
                activeCameraId = backCameraIds[backCameraIndex]
                activeCameraLabel = "back:$backCameraIndex"
                true
            }
        }
        if (shouldReopen) {
            camHandler.post { reopenCamera() }
        }
    }

    fun cycleBackCamera() {
        val mgr = context.getSystemService(Context.CAMERA_SERVICE) as CameraManager
        val idList = safeCameraIdList(mgr)
        val shouldReopen = synchronized(camLock) {
            refreshCameraListLocked(mgr, idList)
            if (backCameraIds.isEmpty()) return@synchronized false
            lensFacing = CameraCharacteristics.LENS_FACING_BACK
            backCameraIndex = (backCameraIndex + 1) % backCameraIds.size
            activeCameraId = backCameraIds[backCameraIndex]
            activeCameraLabel = "back:$backCameraIndex"
            true
        }
        if (shouldReopen) {
            camHandler.post { reopenCamera() }
        }
    }

    fun cameraStatusSummary(): String {
        val mgr = context.getSystemService(Context.CAMERA_SERVICE) as CameraManager
        val idList = safeCameraIdList(mgr)
        return synchronized(camLock) {
            refreshCameraListLocked(mgr, idList)
            val facingStr = if (lensFacing == CameraCharacteristics.LENS_FACING_FRONT) "front" else "back"
            val idStr = activeCameraId ?: "default"
            "cam_facing=$facingStr cam_id=$idStr back_cams=${backCameraIds.size} back_idx=$backCameraIndex label=$activeCameraLabel"
        }
    }

    private fun safeCameraIdList(mgr: CameraManager): List<String> {
        var lastErr: Throwable? = null
        repeat(5) { attempt ->
            if (!running.get() || Thread.currentThread().isInterrupted) {
                return emptyList()
            }
            try {
                return mgr.cameraIdList.toList()
            } catch (e: ArrayIndexOutOfBoundsException) {
                lastErr = e
                Log.w(tag, "cameraIdList transient ArrayMap race (attempt ${attempt + 1})", e)
            } catch (e: CameraAccessException) {
                lastErr = e
                Log.w(tag, "cameraIdList CameraAccessException (attempt ${attempt + 1})", e)
            }

            try {
                Thread.sleep(120L * (attempt + 1))
            } catch (_: InterruptedException) {
                Thread.currentThread().interrupt()
                return emptyList()
            }
        }
        Log.e(tag, "cameraIdList failed after retries", lastErr)
        return emptyList()
    }
}
