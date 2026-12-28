package com.wimp.service

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.graphics.drawable.Icon
import android.net.LocalServerSocket
import android.net.LocalSocket
import android.os.Build
import android.os.IBinder
import android.os.PowerManager
import android.util.Log
import java.io.DataInputStream
import java.io.DataOutputStream
import java.io.EOFException
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.concurrent.atomic.AtomicBoolean

class CamForegroundService : Service() {

    companion object {
        private const val TAG = "WimpSvc"
        private const val CHANNEL_ID = "wimp_fg"
        private const val NOTIF_RUNNING_ID = 1001
        private const val NOTIF_STOPPED_ID = 1002
        private const val REQ_START = 2001
        private const val REQ_STOP = 2002
        private const val SOCKET_NAME = "mycam"
        private const val HEADER_SIZE = 24
        private const val MSG_HELLO: Short = 1
        private const val MSG_ACK: Short = 2
        private const val MSG_PING: Int = 7
        private const val MSG_PONG: Short = 8

        const val ACTION_START = "com.wimp.service.START"
        const val ACTION_STOP = "com.wimp.service.STOP"
        const val ACTION_TOGGLE_CAMERA = "com.wimp.service.TOGGLE_CAMERA"
        const val ACTION_CYCLE_BACK_CAMERA = "com.wimp.service.CYCLE_BACK_CAMERA"
    }

    private val running = AtomicBoolean(false)
    private var serverSocket: LocalServerSocket? = null
    private var acceptThread: Thread? = null
    private var wakeLock: PowerManager.WakeLock? = null

    @Volatile private var activeStreamer: CameraStreamer? = null
    @Volatile private var activeClient: LocalSocket? = null

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onCreate() {
        super.onCreate()
        createNotificationChannel()
        val pm = getSystemService(Context.POWER_SERVICE) as PowerManager
        wakeLock = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "$TAG:WakeLock").apply {
            setReferenceCounted(false)
            acquire()
        }
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_STOP -> {
                stopForeground(Service.STOP_FOREGROUND_REMOVE)
                stopSelf()
                return START_NOT_STICKY
            }
            ACTION_TOGGLE_CAMERA -> {
                activeStreamer?.toggleFrontBack()
                return START_STICKY
            }
            ACTION_CYCLE_BACK_CAMERA -> {
                activeStreamer?.cycleBackCamera()
                return START_STICKY
            }
        }

        val nm = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        nm.cancel(NOTIF_STOPPED_ID)

        val notif = buildRunningNotification()
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.UPSIDE_DOWN_CAKE) {
            startForeground(NOTIF_RUNNING_ID, notif, ServiceInfo.FOREGROUND_SERVICE_TYPE_CAMERA)
        } else {
            @Suppress("DEPRECATION")
            startForeground(NOTIF_RUNNING_ID, notif)
        }

        if (running.compareAndSet(false, true)) {
            acceptThread = Thread({ acceptLoop() }, "mycam-accept").apply {
                isDaemon = true
                start()
            }
        }
        return START_STICKY
    }

    private fun acceptLoop() {
        try {
            val server = LocalServerSocket(SOCKET_NAME)
            serverSocket = server
            Log.i(TAG, "listening on localabstract:$SOCKET_NAME")

            while (running.get()) {
                val client = try {
                    server.accept()
                } catch (e: Exception) {
                    if (running.get()) Log.w(TAG, "accept error: ${e.message}")
                    break
                }
                handleClient(client)
            }
        } catch (e: Exception) {
            Log.e(TAG, "failed to bind localabstract:$SOCKET_NAME", e)
        } finally {
            stopActiveSession()
            runCatching { serverSocket?.close() }
            serverSocket = null
        }
    }

    private fun handleClient(client: LocalSocket) {
        stopActiveSession()
        activeClient = client

        try {
            val input = DataInputStream(client.inputStream)
            val output = DataOutputStream(client.outputStream)

            while (running.get()) {
                val hdrBytes = ByteArray(HEADER_SIZE)
                try {
                    input.readFully(hdrBytes)
                } catch (_: EOFException) {
                    break
                } catch (e: Exception) {
                    Log.w(TAG, "read header error: ${e.message}")
                    break
                }

                val buf = ByteBuffer.wrap(hdrBytes).order(ByteOrder.BIG_ENDIAN)
                val m0 = buf.get().toInt().toChar()
                val m1 = buf.get().toInt().toChar()
                val m2 = buf.get().toInt().toChar()
                val m3 = buf.get().toInt().toChar()
                if (m0 != 'M' || m1 != 'C' || m2 != 'A' || m3 != 'M') {
                    Log.w(TAG, "bad magic: $m0$m1$m2$m3")
                    break
                }

                val msgType = buf.short.toInt() and 0xFFFF
                val flags = buf.int
                val ptsUs = buf.long
                val payloadLen = buf.int
                val reserved = buf.short

                if (payloadLen < 0 || payloadLen > 16 * 1024 * 1024) {
                    Log.w(TAG, "invalid payloadLen=$payloadLen")
                    break
                }
                if (payloadLen > 0) {
                    val discard = ByteArray(payloadLen)
                    input.readFully(discard)
                }

                when (msgType) {
                    MSG_HELLO.toInt() -> {
                        val ackPayload = "android-fg ok".encodeToByteArray()
                        val ackHdr = buildHeader(MSG_ACK, 0, 0L, ackPayload.size, reserved)
                        output.write(ackHdr)
                        output.write(ackPayload)
                        output.flush()

                        // Hand off socket ownership completely to CameraStreamer.
                        val streamer = CameraStreamer(this, client)
                        activeStreamer = streamer
                        streamer.start()
                        streamer.join()
                        return
                    }
                    MSG_PING -> {
                        val pongHdr = buildHeader(MSG_PONG, flags, ptsUs, 0, reserved)
                        output.write(pongHdr)
                        output.flush()
                    }
                }
            }
        } catch (e: Exception) {
            Log.w(TAG, "client session ended: ${e.message}")
        } finally {
            stopActiveSession()
        }
    }

    private fun stopActiveSession() {
        val streamer = activeStreamer
        activeStreamer = null
        streamer?.stop()

        val client = activeClient
        activeClient = null
        runCatching { client?.close() }
    }

    private fun buildHeader(
        msgType: Short,
        flags: Int,
        ptsUs: Long,
        payloadLen: Int,
        reserved: Short
    ): ByteArray {
        val out = ByteArray(HEADER_SIZE)
        val buf = ByteBuffer.wrap(out).order(ByteOrder.BIG_ENDIAN)
        buf.put('M'.code.toByte())
        buf.put('C'.code.toByte())
        buf.put('A'.code.toByte())
        buf.put('M'.code.toByte())
        buf.putShort(msgType)
        buf.putInt(flags)
        buf.putLong(ptsUs)
        buf.putInt(payloadLen)
        buf.putShort(reserved)
        return out
    }

    private fun createNotificationChannel() {
        val nm = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        val ch = NotificationChannel(
            CHANNEL_ID,
            "PhoneCam USB Bridge",
            NotificationManager.IMPORTANCE_LOW
        )
        nm.createNotificationChannel(ch)
    }

    override fun onDestroy() {
        running.set(false)
        stopActiveSession()
        runCatching { serverSocket?.close() }
        acceptThread?.interrupt()
        wakeLock?.let {
            if (it.isHeld) it.release()
        }
        wakeLock = null
        showStoppedNotification()
        super.onDestroy()
    }

    private fun startServicePendingIntent(): PendingIntent {
        val intent = Intent(this, CamForegroundService::class.java).apply {
            action = ACTION_START
        }
        return PendingIntent.getService(
            this,
            REQ_START,
            intent,
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
        )
    }

    private fun stopServicePendingIntent(): PendingIntent {
        val intent = Intent(this, CamForegroundService::class.java).apply {
            action = ACTION_STOP
        }
        return PendingIntent.getService(
            this,
            REQ_STOP,
            intent,
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
        )
    }

    private fun buildRunningNotification(): Notification {
        val builder = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            Notification.Builder(this, CHANNEL_ID)
        } else {
            @Suppress("DEPRECATION")
            Notification.Builder(this)
        }

        val stopAction = Notification.Action.Builder(
            Icon.createWithResource(this, android.R.drawable.ic_menu_close_clear_cancel),
            "Stop",
            stopServicePendingIntent()
        ).build()

        return builder
        .setContentTitle("WIMP running")
        .setContentText("Streaming on localabstract:$SOCKET_NAME")
        .setSmallIcon(android.R.drawable.ic_menu_camera)
        .setOngoing(true)
        .addAction(stopAction)
        .build()
    }

    private fun showStoppedNotification() {
        val nm = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        val builder = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            Notification.Builder(this, CHANNEL_ID)
        } else {
            @Suppress("DEPRECATION")
            Notification.Builder(this)
        }

        val startAction = Notification.Action.Builder(
            Icon.createWithResource(this, android.R.drawable.ic_media_play),
            "Start",
            startServicePendingIntent()
        ).build()

        val notif = builder
        .setContentTitle("WIMP stopped")
        .setContentText("Tap Start to resume camera bridge")
        .setSmallIcon(android.R.drawable.ic_menu_camera)
        .setOngoing(false)
        .addAction(startAction)
        .build()

        nm.notify(NOTIF_STOPPED_ID, notif)
    }
}
