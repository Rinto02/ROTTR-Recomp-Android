package com.rottr.recomp;

import android.content.ContentResolver;
import android.database.Cursor;
import android.net.Uri;
import android.provider.DocumentsContract;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.util.HashMap;
import java.util.Locale;
import java.util.Map;

/** Looks up files in the folder chosen with Android's folder picker. */
final class GameFolder {
    private static final int MAX_MODULE_BYTES = 512 * 1024 * 1024;
    private static final Map<String, Map<String, Uri>> FILE_INDEXES = new HashMap<>();

    private GameFolder() {}

    /** Returns the named file directly inside the folder (ignoring case), or null. */
    static void invalidateCache(Uri tree) {
        synchronized (FILE_INDEXES) {
            FILE_INDEXES.remove(tree.toString());
        }
    }

    static Uri findFile(ContentResolver resolver, Uri tree, String name)
            throws IOException {
        String treeKey = tree.toString();
        synchronized (FILE_INDEXES) {
            Map<String, Uri> files = FILE_INDEXES.get(treeKey);
            if (files == null) {
                Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(
                        tree, DocumentsContract.getTreeDocumentId(tree));
                String[] columns = {DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                        DocumentsContract.Document.COLUMN_DISPLAY_NAME};
                files = new HashMap<>();
                try (Cursor cursor = resolver.query(children, columns, null, null, null)) {
                    if (cursor == null)
                        throw new IOException("Android could not list the selected game folder");
                    while (cursor.moveToNext()) {
                        String documentId = cursor.getString(0);
                        String displayName = cursor.getString(1);
                        if (documentId != null && displayName != null) {
                            Uri file = DocumentsContract.buildDocumentUriUsingTree(
                                    tree, documentId);
                            files.put(displayName.toLowerCase(Locale.ROOT), file);
                        }
                    }
                }
                FILE_INDEXES.put(treeKey, files);
                LogUtils.i("ROTTR-GameFolder",
                        "Indexed " + files.size() + " direct entries in selected game folder");
            }
            return files.get(name.toLowerCase(Locale.ROOT));
        }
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
