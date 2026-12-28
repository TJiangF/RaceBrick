package com.example.navbridge

/**
 * Clap-slate sync code shared by the device race-start slate and Race Log UI:
 * uppercase hex of the session UUID (dashes removed) first 8 chars, e.g.
 * `a1b2c3d4-...` -> `A1B2C3D4`. Returns null when there are no hex chars.
 */
fun syncCode(uuid: String): String? {
    val out = StringBuilder(8)
    for (ch in uuid) {
        if (ch in '0'..'9' || ch in 'a'..'f' || ch in 'A'..'F') {
            out.append(ch.uppercaseChar())
            if (out.length == 8) break
        }
    }
    return if (out.isEmpty()) null else out.toString()
}
