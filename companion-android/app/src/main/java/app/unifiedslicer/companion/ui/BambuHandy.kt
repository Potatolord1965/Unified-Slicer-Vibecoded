package app.unifiedslicer.companion.ui

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.widget.Toast

private const val BAMBU_HANDY = "bbl.intl.bambulab.com"

/** Opens Bambu Handy, or its store page when it isn't installed. Handy has no known link to one printer. */
fun openBambuHandy(context: Context) {
    val intent = context.packageManager.getLaunchIntentForPackage(BAMBU_HANDY)
        ?: Intent(Intent.ACTION_VIEW, Uri.parse("https://play.google.com/store/apps/details?id=$BAMBU_HANDY"))
    runCatching { context.startActivity(intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) }
        .onFailure { Toast.makeText(context, "Bambu Handy couldn't be opened.", Toast.LENGTH_LONG).show() }
}
