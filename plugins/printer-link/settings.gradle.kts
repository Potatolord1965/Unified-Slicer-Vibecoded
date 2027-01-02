pluginManagement { repositories { mavenCentral(); gradlePluginPortal() } }

dependencyResolutionManagement {
    repositoriesMode.set(RepositoriesMode.FAIL_ON_PROJECT_REPOS)
    repositories { mavenCentral() }
    versionCatalogs { create("libs") { from(files("../../companion-android/gradle/libs.versions.toml")) } }
}

rootProject.name = "unified-printer-link"

// The printer protocols of the phone app, used as they are. A build of its own, so that neither
// the phone app nor the slicer changes with the plugin.
include(":core")
project(":core").projectDir = file("../../companion-android/core")
