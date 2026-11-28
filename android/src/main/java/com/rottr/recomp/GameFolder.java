package com.rottr.recomp;

import android.content.ContentResolver;
import android.database.Cursor;
import android.net.Uri;
import android.provider.DocumentsContract;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;

/** Looks up files in the folder chosen with Android's folder picker. */
final class GameFolder {
    private static final int MAX_MODULE_BYTES = 512 * 1024 * 1024;

    private GameFolder() {}

    /** Returns the named file directly inside the folder (ignoring case), or null. */
    static Uri findFile(ContentResolver resolver, Uri tree, String name) {
        Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(
                tree, DocumentsContract.getTreeDocumentId(tree));
        String[] columns = {DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                DocumentsContract.Document.COLUMN_DISPLAY_NAME};
        try (Cursor cursor = resolver.query(children, columns, null, null, null)) {
            while (cursor != null && cursor.moveToNext()) {
                if (name.equalsIgnoreCase(cursor.getString(1))) {
                    return DocumentsContract.buildDocumentUriUsingTree(tree, cursor.getString(0));
                }
            }
        }
        return null;
    }

    /** Reads one DLL from the selected game folder for the native PE loader. */
    static byte[] readNamedFile(ContentResolver resolver, Uri tree, String name)
            throws IOException {
        Uri file = findFile(resolver, tree, name);
        if (file == null) return null;
        try (InputStream input = resolver.openInputStream(file);
             ByteArrayOutputStream output = new ByteArrayOutputStream()) {
            if (input == null) throw new IOException("Could not open " + name);
            byte[] buffer = new byte[64 * 1024];
            int count;
            while ((count = input.read(buffer)) != -1) {
                if (output.size() > MAX_MODULE_BYTES - count)
                    throw new IOException(name + " exceeds the 512 MiB limit");
                output.write(buffer, 0, count);
            }
            return output.toByteArray();
        }
    }
}
