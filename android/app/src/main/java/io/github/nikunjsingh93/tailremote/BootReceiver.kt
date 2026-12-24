package io.github.nikunjsingh93.tailremote

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent

class BootReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent) {
        if (Settings(context).startOnBoot) HostService.start(context)
    }
}
