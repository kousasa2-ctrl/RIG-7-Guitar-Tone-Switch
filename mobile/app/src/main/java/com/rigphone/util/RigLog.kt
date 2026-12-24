package com.rigphone.util

import android.content.Context
import android.util.Log
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.atomic.AtomicReference

object RigLog {
    const val TAG = "RigPhone"
    private val fileRef = AtomicReference<File?>(null)
    private val fmt = SimpleDateFormat("yyyy-MM-dd HH:mm:ss.SSS", Locale.US)

    fun init(context: Context) {
        try {
            val dir = File(context.filesDir, "logs")
            dir.mkdirs()
            fileRef.set(File(dir, "rigphone.log"))
            i("RigLog initialized file=${fileRef.get()?.absolutePath}")
        } catch (t: Throwable) {
            Log.e(TAG, "RigLog init failed", t)
        }
    }

    fun d(msg: String) { Log.d(TAG, msg) }
    fun i(msg: String) { Log.i(TAG, msg); append("I", msg, null) }
    fun w(msg: String, t: Throwable? = null) { Log.w(TAG, msg, t); append("W", msg, t) }
    fun e(msg: String, t: Throwable? = null) { Log.e(TAG, msg, t); append("E", msg, t) }

    private fun append(level: String, msg: String, t: Throwable?) {
        val f = fileRef.get() ?: return
        try {
            val ts = fmt.format(Date())
            val line = buildString {
                append(ts).append(" [").append(level).append("] ").append(msg)
                if (t != null) append(" :: ").append(t.toString())
                append('\n')
            }
            f.appendText(line)
        } catch (_: Throwable) {
            // never crash app because of logging
        }
    }
}
