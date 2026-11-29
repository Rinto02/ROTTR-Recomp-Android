package com.rottr.recomp;

import android.content.ContentResolver;
import android.database.Cursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.DocumentsContract;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;

/** Looks up files in the folder chosen with Android's folder picker. */
final class GameFolder {
    private static final int MAX_MODULE_BYTES = 512 * 1024 * 1024;
    private static final int MAX_CENSUS_FILES = 100000;
    private static final int MAX_FOLDER_DEPTH = 64;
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
        return readDocument(resolver, file.toString());
    }

    /** Returns alternating relative paths and document URIs for every EXE and DLL. */
    static String[] listPeFiles(ContentResolver resolver, Uri tree) throws IOException {
        List<String> files = new ArrayList<>();
        Set<String> visited = new HashSet<>();
        enumeratePeFiles(resolver, tree, DocumentsContract.getTreeDocumentId(tree), "",
                0, visited, files);
        return files.toArray(new String[0]);
    }

    private static void enumeratePeFiles(ContentResolver resolver, Uri tree, String documentId,
                                         String parentPath, int depth, Set<String> visited,
                                         List<String> files) throws IOException {
        if (depth > MAX_FOLDER_DEPTH)
            throw new IOException("Selected game folder exceeds the 64-level scan depth");
        if (!visited.add(documentId)) return;
        Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, documentId);
        String[] columns = {DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                DocumentsContract.Document.COLUMN_MIME_TYPE};
        try (Cursor cursor = resolver.query(children, columns, null, null, null)) {
            if (cursor == null)
                throw new IOException("Android could not enumerate the selected game folder");
            while (cursor.moveToNext()) {
                String childId = cursor.getString(0);
                String displayName = cursor.getString(1);
                String mimeType = cursor.getString(2);
                if (childId == null || displayName == null) continue;
                String relativePath = parentPath.isEmpty()
                        ? displayName : parentPath + "/" + displayName;
                if (DocumentsContract.Document.MIME_TYPE_DIR.equals(mimeType)) {
                    enumeratePeFiles(resolver, tree, childId, relativePath, depth + 1,
                            visited, files);
                } else {
                    String lowerName = displayName.toLowerCase(Locale.ROOT);
                    if (lowerName.endsWith(".exe") || lowerName.endsWith(".dll")) {
                        Uri file = DocumentsContract.buildDocumentUriUsingTree(tree, childId);
                        files.add(relativePath);
                        files.add(file.toString());
                        if (files.size() / 2 > MAX_CENSUS_FILES)
                            throw new IOException("Selected folder contains more than "
                                    + MAX_CENSUS_FILES + " EXE/DLL files");
                    }
                }
            }
        }
    }

    /** Opens a document URI and returns a detached native file descriptor, or -1. */
    static int openFileDescriptor(ContentResolver resolver, String documentUri) {
        try {
            Uri uri = Uri.parse(documentUri);
            ParcelFileDescriptor pfd = resolver.openFileDescriptor(uri, "r");
            if (pfd == null) return -1;
            return pfd.detachFd();
        } catch (IOException e) {
            LogUtils.e("ROTTR-GameFolder", "Could not open " + documentUri, e);
            return -1;
        }
    }

    /** Recursively indexes the selected folder tree into parallel string arrays. */
    static String[] indexTree(ContentResolver resolver, Uri tree) throws IOException {
        List<String> out = new ArrayList<>();
        Set<String> visited = new HashSet<>();
        enumerateTree(resolver, tree, DocumentsContract.getTreeDocumentId(tree), "", 0, visited, out);
        return out.toArray(new String[0]);
    }

    private static void enumerateTree(ContentResolver resolver, Uri tree, String documentId,
                                      String parentPath, int depth, Set<String> visited,
                                      List<String> out) throws IOException {
        if (depth > MAX_FOLDER_DEPTH)
            throw new IOException("Selected game folder exceeds the 64-level scan depth");
        if (!visited.add(documentId)) return;
        Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, documentId);
        String[] columns = {DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                DocumentsContract.Document.COLUMN_MIME_TYPE,
                DocumentsContract.Document.COLUMN_SIZE};
        try (Cursor cursor = resolver.query(children, columns, null, null, null)) {
            if (cursor == null)
                throw new IOException("Android could not enumerate the selected game folder");
            while (cursor.moveToNext()) {
                String childId = cursor.getString(0);
                String displayName = cursor.getString(1);
                String mimeType = cursor.getString(2);
                Long sizeValue = null;
                int sizeIndex = cursor.getColumnIndex(DocumentsContract.Document.COLUMN_SIZE);
                if (sizeIndex >= 0 && !cursor.isNull(sizeIndex))
                    sizeValue = cursor.getLong(sizeIndex);
                if (childId == null || displayName == null) continue;
                String relativePath = parentPath.isEmpty()
                        ? displayName : parentPath + "/" + displayName;
                boolean isDir = DocumentsContract.Document.MIME_TYPE_DIR.equals(mimeType);
                Uri file = DocumentsContract.buildDocumentUriUsingTree(tree, childId);
                out.add(relativePath);
                out.add(file.toString());
                out.add(sizeValue == null ? "0" : String.valueOf(sizeValue));
                out.add(isDir ? "1" : "0");
                if (isDir) {
                    enumerateTree(resolver, tree, childId, relativePath, depth + 1, visited, out);
                }
            }
        }
    }

    /** Reads one indexed document for census or dependency loading. */
    static byte[] readDocument(ContentResolver resolver, String documentUri)
            throws IOException {
        Uri file = Uri.parse(documentUri);
        try (InputStream input = resolver.openInputStream(file);
             ByteArrayOutputStream output = new ByteArrayOutputStream()) {
            if (input == null) throw new IOException("Could not open " + file);
            byte[] buffer = new byte[64 * 1024];
            int count;
            while ((count = input.read(buffer)) != -1) {
                if (output.size() > MAX_MODULE_BYTES - count)
                    throw new IOException(file + " exceeds the 512 MiB limit");
                output.write(buffer, 0, count);
            }
            return output.toByteArray();
        }
    }
}
