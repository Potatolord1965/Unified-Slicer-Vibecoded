plugins {
    alias(libs.plugins.kotlin.jvm)
    alias(libs.plugins.kotlin.serialization) apply false
    application
}

java {
    sourceCompatibility = JavaVersion.VERSION_17
    targetCompatibility = JavaVersion.VERSION_17
}

kotlin { compilerOptions { jvmTarget.set(org.jetbrains.kotlin.gradle.dsl.JvmTarget.JVM_17) } }

application {
    mainClass.set("app.unifiedslicer.halink.MainKt")
    applicationName = "unified-printer-link"
    // Runs beside Home Assistant on small machines; it holds a few kilobytes of status.
    applicationDefaultJvmArgs = listOf("-Xmx128m", "-XX:+UseSerialGC", "-XX:TieredStopAtLevel=1", "-Djava.awt.headless=true")
}

distributions { main { contents { from("deploy") } } }

dependencies {
    implementation(project(":core"))
    implementation(libs.paho)
    implementation("com.google.zxing:core:3.5.3")
    testImplementation(libs.junit)
}

// The plugin file Unified Slicer installs, with the service inside it.
tasks.register<Exec>("wheel") {
    dependsOn("installDist")
    commandLine("python3", "build_wheel.py", "build/install/unified-printer-link", "build/dist")
}
