package com.rigphone.ui.theme

import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.unit.dp
import androidx.compose.foundation.shape.RoundedCornerShape

// Dark Studio palette (spec)
val Bg        = Color(0xFF121316)
val Card1     = Color(0xFF1A1B1E)
val Card2     = Color(0xFF24262B)
val Stroke    = Color(0xFF32353C)
val Cyan      = Color(0xFF00D4FF)
val Blue      = Color(0xFF3182CE)
val Green     = Color(0xFF3DD67A)
val Red       = Color(0xFFFF4D4D)
val TextMain  = Color(0xFFF0F2F5)
val TextSub   = Color(0xFF8A909E)

val CardShape = RoundedCornerShape(16.dp)
val ChipShape = RoundedCornerShape(12.dp)
val MinTouch  = 48.dp

private val Scheme = darkColorScheme(
    primary = Blue,
    secondary = Cyan,
    background = Bg,
    surface = Card1,
    onPrimary = TextMain,
    onSecondary = Bg,
    onBackground = TextMain,
    onSurface = TextMain,
    error = Red
)

@Composable
fun RigPhoneTheme(content: @Composable () -> Unit) {
    MaterialTheme(colorScheme = Scheme, content = content)
}
