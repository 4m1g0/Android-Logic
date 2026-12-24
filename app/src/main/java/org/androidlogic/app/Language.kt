package org.androidlogic.app

import android.app.Activity
import android.app.LocaleManager
import android.content.Context
import android.content.res.Configuration
import android.os.Build
import android.os.LocaleList
import androidx.core.content.edit
import java.util.Locale

/** The language of the texts, chosen in the settings; empty = the one of the phone. Android keeps it from version 13 on, before that we do. */
object Language {
    /** As in `res/xml/locales.xml`, each one with its own name. */
    val ALL = listOf("en" to "English", "es" to "Español", "ja" to "日本語")

    private fun prefs(c: Context) = c.getSharedPreferences("language", Context.MODE_PRIVATE)

    fun of(c: Context): String =
        if (Build.VERSION.SDK_INT >= 33) c.getSystemService(LocaleManager::class.java).applicationLocales.takeIf { !it.isEmpty }?.get(0)?.language ?: ""
        else prefs(c).getString("tag", "")!!

    /** The screen is made again; the capture goes on. */
    fun set(a: Activity, tag: String) {
        if (tag == of(a)) return
        if (Build.VERSION.SDK_INT >= 33) {
            a.getSystemService(LocaleManager::class.java).applicationLocales = LocaleList.forLanguageTags(tag)
        } else {
            prefs(a).edit(commit = true) { putString("tag", tag) }
            a.recreate()
        }
    }

    /** For `attachBaseContext`: nothing to do where Android does it. */
    fun wrap(base: Context): Context {
        if (Build.VERSION.SDK_INT >= 33) return base
        val tag = prefs(base).getString("tag", "")!!
        val locales = if (tag.isEmpty()) android.content.res.Resources.getSystem().configuration.locales else LocaleList(Locale.forLanguageTag(tag))
        LocaleList.setDefault(locales)                              // for the numbers
        return if (tag.isEmpty()) base else base.createConfigurationContext(Configuration().apply { setLocales(locales) })
    }
}
