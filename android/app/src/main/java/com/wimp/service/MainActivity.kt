package com.wimp.service

import android.app.Activity
import android.content.Intent
import android.os.Bundle

class MainActivity : Activity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        startForegroundService(
            Intent(this, CamForegroundService::class.java).apply {
                action = CamForegroundService.ACTION_START
            }
        )
        finish()
    }
}
