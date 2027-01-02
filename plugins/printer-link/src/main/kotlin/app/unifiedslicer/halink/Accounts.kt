package app.unifiedslicer.halink

import app.unifiedslicer.companion.core.model.Account
import app.unifiedslicer.companion.core.net.LenientJson
import kotlinx.serialization.builtins.ListSerializer
import java.nio.file.Files
import java.nio.file.Path
import java.nio.file.StandardCopyOption.ATOMIC_MOVE
import java.nio.file.StandardCopyOption.REPLACE_EXISTING
import java.nio.file.attribute.PosixFilePermissions
import kotlin.io.path.exists
import kotlin.io.path.readText
import kotlin.io.path.writeText

/** The saved accounts and printers, in a file only the service's own user can read. */
class AccountFile(private val file: Path) {
    private val format = ListSerializer(Account.serializer())
    private var list: List<Account> = if (file.exists()) LenientJson.decodeFromString(format, file.readText()) else emptyList()

    @Synchronized fun all(): List<Account> = list

    @Synchronized fun change(edit: (List<Account>) -> List<Account>) {
        val next = edit(list)
        val tmp = file.resolveSibling(file.fileName.toString() + ".new")
        Files.deleteIfExists(tmp)
        Files.createFile(tmp, PosixFilePermissions.asFileAttribute(PosixFilePermissions.fromString("rw-------")))
        tmp.writeText(LenientJson.encodeToString(format, next))
        Files.move(tmp, file, ATOMIC_MOVE, REPLACE_EXISTING)
        list = next
    }
}
