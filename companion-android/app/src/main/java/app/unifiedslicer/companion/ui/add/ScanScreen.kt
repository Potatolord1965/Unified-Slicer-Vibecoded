package app.unifiedslicer.companion.ui.add

import android.Manifest
import android.content.Intent
import android.content.pm.PackageManager
import android.net.Uri
import android.provider.Settings
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.FlashlightOff
import androidx.compose.material.icons.filled.FlashlightOn
import androidx.compose.material.icons.filled.Wifi
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.platform.LocalContext
import androidx.lifecycle.compose.LocalLifecycleOwner
import androidx.compose.ui.text.SpanStyle
import androidx.compose.ui.text.buildAnnotatedString
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.withStyle
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.core.content.ContextCompat
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.LifecycleEventObserver
import com.google.zxing.BarcodeFormat
import com.google.zxing.ResultPoint
import com.journeyapps.barcodescanner.BarcodeCallback
import com.journeyapps.barcodescanner.BarcodeResult
import com.journeyapps.barcodescanner.BarcodeView
import com.journeyapps.barcodescanner.DefaultDecoderFactory

private val Ink = Color(0xFFF2F2F3)
private val Muted = Color(0xFFA1A1A8)
private val Sheet = Color(0xFF17171A)
private val Line = Color(0xFF2A2A2E)

/**
 * Scans the sign-in code Unified Slicer shows (Accounts > Sign in on phone), with the steps to find
 * it underneath. The camera shows inside the frame only; it is always dark, like a camera app.
 */
@Composable
fun ScanScreen(onCode: (String) -> Unit, onClose: () -> Unit) {
    val context = LocalContext.current
    var granted by remember {
        mutableStateOf(ContextCompat.checkSelfPermission(context, Manifest.permission.CAMERA) == PackageManager.PERMISSION_GRANTED)
    }
    var asked by remember { mutableStateOf(false) }
    val ask = rememberLauncherForActivityResult(ActivityResultContracts.RequestPermission()) { granted = it; asked = true }
    LaunchedEffect(Unit) { if (!granted) ask.launch(Manifest.permission.CAMERA) }
    var torch by remember { mutableStateOf(false) }

    Box(
        Modifier.fillMaxSize().background(
            Brush.radialGradient(listOf(Color(0xFF1C1C21), Color(0xFF0B0B0D), Color(0xFF060607))),
        ),
    ) {
        Column(Modifier.fillMaxSize()) {
            Row(
                Modifier.fillMaxWidth().statusBarsPadding().padding(horizontal = 12.dp, vertical = 4.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                RoundButton(onClose) { Icon(Icons.Filled.Close, "Close", tint = Ink) }
                Text("Scan code", Modifier.weight(1f), color = Ink, fontSize = 17.sp, fontWeight = FontWeight.SemiBold, textAlign = TextAlign.Center)
                RoundButton({ torch = !torch }, enabled = granted) {
                    Icon(if (torch) Icons.Filled.FlashlightOn else Icons.Filled.FlashlightOff, if (torch) "Turn off torch" else "Turn on torch", tint = Ink)
                }
            }
            Column(Modifier.fillMaxWidth().padding(top = 24.dp), horizontalAlignment = Alignment.CenterHorizontally) {
                Box(Modifier.size(240.dp), contentAlignment = Alignment.Center) {
                    Box(Modifier.size(224.dp).clip(RoundedCornerShape(28.dp)).background(Color(0x08F2F2F3))) {
                        if (granted) CameraView(torch, onCode)
                    }
                    FrameCorners(Modifier.fillMaxSize())
                }
                Text(
                    if (granted) "Point at the code on your computer" else "Allow the camera to scan the code",
                    Modifier.padding(top = 16.dp), color = Muted, fontSize = 15.sp,
                )
                if (!granted && asked) {
                    Button(
                        onClick = {
                            context.startActivity(
                                Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS, Uri.fromParts("package", context.packageName, null)),
                            )
                        },
                        modifier = Modifier.padding(top = 12.dp),
                        colors = ButtonDefaults.buttonColors(containerColor = Ink, contentColor = Color(0xFF060607)),
                    ) { Text("Open settings") }
                }
            }
            Spacer(Modifier.weight(1f))
            Guide()
        }
    }

    // Back from the app's settings with the camera allowed.
    val lifecycle = LocalLifecycleOwner.current.lifecycle
    DisposableEffect(lifecycle) {
        val observer = LifecycleEventObserver { _, e ->
            if (e == Lifecycle.Event.ON_RESUME && !granted) {
                granted = ContextCompat.checkSelfPermission(context, Manifest.permission.CAMERA) == PackageManager.PERMISSION_GRANTED
            }
        }
        lifecycle.addObserver(observer)
        onDispose { lifecycle.removeObserver(observer) }
    }
}

@Composable
private fun CameraView(torch: Boolean, onCode: (String) -> Unit) {
    val lifecycle = LocalLifecycleOwner.current.lifecycle
    var done by remember { mutableStateOf(false) }
    val context = LocalContext.current
    val view = remember {
        BarcodeView(context).apply {
            // A TextureView, so the preview is clipped to the rounded frame.
            setUseTextureView(true)
            decoderFactory = DefaultDecoderFactory(listOf(BarcodeFormat.QR_CODE))
            marginFraction = 0.02
        }
    }
    DisposableEffect(lifecycle) {
        val callback = object : BarcodeCallback {
            override fun barcodeResult(result: BarcodeResult) {
                val text = result.text ?: return
                if (done) return
                done = true
                onCode(text)
            }

            override fun possibleResultPoints(resultPoints: MutableList<ResultPoint>) = Unit
        }
        val observer = LifecycleEventObserver { _, e ->
            when (e) {
                Lifecycle.Event.ON_RESUME -> { view.resume(); view.decodeSingle(callback) }
                Lifecycle.Event.ON_PAUSE -> view.pause()
                else -> Unit
            }
        }
        lifecycle.addObserver(observer)
        onDispose {
            lifecycle.removeObserver(observer)
            view.pause()
        }
    }
    LaunchedEffect(torch) { view.setTorch(torch) }
    AndroidView({ view }, Modifier.fillMaxSize())
}

/** Rounded corner brackets and the green scan line, as in the design. */
@Composable
private fun FrameCorners(modifier: Modifier) {
    Canvas(modifier) {
        val w = size.width
        val i = 2.dp.toPx() // keeps the 4 dp stroke inside the box
        val r = 28.dp.toPx()
        val arm = 44.dp.toPx()
        val e = w - i
        val stroke = Stroke(width = 4.dp.toPx(), cap = StrokeCap.Round)
        fun corner(x0: Float, y0: Float, arcLeft: Float, arcTop: Float, start: Float, x1: Float, y1: Float) = Path().apply {
            moveTo(x0, y0)
            arcTo(Rect(Offset(arcLeft, arcTop), Size(2 * r, 2 * r)), start, 90f, false)
            lineTo(x1, y1)
        }
        drawPath(corner(i, arm, i, i, 180f, arm, i), Ink, style = stroke)
        drawPath(corner(w - arm, i, e - 2 * r, i, 270f, e, arm), Ink, style = stroke)
        drawPath(corner(e, w - arm, e - 2 * r, e - 2 * r, 0f, w - arm, e), Ink, style = stroke)
        drawPath(corner(arm, e, i, e - 2 * r, 90f, i, w - arm), Ink, style = stroke)
        drawLine(Color(0xCC3DD68C), Offset(w * 0.14f, w / 2), Offset(w * 0.86f, w / 2), strokeWidth = 2.dp.toPx(), cap = StrokeCap.Round)
    }
}

@Composable
private fun RoundButton(onClick: () -> Unit, enabled: Boolean = true, content: @Composable () -> Unit) {
    IconButton(onClick = onClick, enabled = enabled, modifier = Modifier.size(44.dp).clip(CircleShape).background(Color(0x1AF2F2F3))) {
        content()
    }
}

@Composable
private fun Guide() {
    Column(
        Modifier.fillMaxWidth()
            .clip(RoundedCornerShape(topStart = 28.dp, topEnd = 28.dp))
            .background(Sheet)
            .navigationBarsPadding()
            .padding(start = 20.dp, end = 20.dp, top = 12.dp, bottom = 24.dp),
        verticalArrangement = Arrangement.spacedBy(14.dp),
    ) {
        Box(Modifier.width(36.dp).height(4.dp).clip(RoundedCornerShape(2.dp)).background(Line).align(Alignment.CenterHorizontally))
        Text("Where to find the code", color = Ink, fontSize = 17.sp, fontWeight = FontWeight.SemiBold)
        Step(1) { append("Open "); bold("Unified Slicer"); append(" on your computer.") }
        Step(2) { append("Go to the "); bold("Accounts"); append(" tab.") }
        Step(3) { append("Click "); bold("Sign in on phone"); append(". A code appears.") }
        Step(4) { append("Point this camera at the code.") }
        Row {
            Icon(Icons.Filled.Wifi, null, Modifier.size(16.dp).padding(top = 1.dp), tint = Muted)
            Spacer(Modifier.width(8.dp))
            Text(
                "Your phone and computer need to be on the same Wi-Fi. The code works for 3 minutes.",
                color = Muted, fontSize = 13.sp, lineHeight = 18.sp,
            )
        }
    }
}

private fun androidx.compose.ui.text.AnnotatedString.Builder.bold(text: String) =
    withStyle(SpanStyle(fontWeight = FontWeight.SemiBold)) { append(text) }

@Composable
private fun Step(n: Int, text: androidx.compose.ui.text.AnnotatedString.Builder.() -> Unit) {
    Row(verticalAlignment = Alignment.Top) {
        Box(Modifier.size(28.dp).clip(CircleShape).background(Line), contentAlignment = Alignment.Center) {
            Text("$n", color = Ink, fontSize = 13.sp, fontWeight = FontWeight.SemiBold)
        }
        Spacer(Modifier.width(12.dp))
        Text(buildAnnotatedString(text), Modifier.padding(top = 4.dp), color = Ink, fontSize = 15.sp, lineHeight = 20.sp)
    }
}
