package com.davemega.hub

import java.io.File

/** No samples, generated-avatar substitution, or directory recency fallback. */
internal object ActiveAvatarSelection {
    fun resolve(selectedPath: String?): File? = selectedPath
        ?.let(::File)
        ?.takeIf { it.isFile && it.length() > 0L }
}
