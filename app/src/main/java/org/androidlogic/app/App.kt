package org.androidlogic.app

import android.app.Application

class App : Application() {
    override fun onCreate() {
        super.onCreate()
        Lab.init(this)
        Analyzer.init(this)
    }
}
