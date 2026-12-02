package com.rottr.recomp;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.AtomicLong;

/**
 * S27: real HTTP transport for the guest's WinHTTP/WinINet calls.
 *
 * The native side owns the Windows handle semantics; this class owns the
 * HttpURLConnection state behind an opaque long. Every send/receive performs a
 * real request. A failure returns false/zero so the native code can report the
 * documented Windows network error instead of inventing a response.
 */
final class HttpBridge {
    private static final int MAX_RESPONSE_BYTES = 64 * 1024 * 1024;
    private static final int CONNECT_TIMEOUT_MS = 15000;
    private static final int READ_TIMEOUT_MS = 30000;
    private static final int WINHTTP_FLAG_SECURE = 0x00800000;
    private static final int WINHTTP_QUERY_STATUS_CODE = 19;
    private static final int WINHTTP_QUERY_RAW_HEADERS = 22;
    private static final int WINHTTP_QUERY_RAW_HEADERS_CRLF = 23;
    private static final int WINHTTP_QUERY_FLAG_NUMBER = 0x20000000;

    private static final AtomicLong NEXT_HANDLE = new AtomicLong(0x40000001L);
    private static final Map<Long, Session> SESSIONS = new ConcurrentHashMap<>();
    private static final Map<Long, Connection> CONNECTIONS = new ConcurrentHashMap<>();
    private static final Map<Long, Request> REQUESTS = new ConcurrentHashMap<>();

    private HttpBridge() {}

    static final class Session {
        final String userAgent;
        final int accessType;
        final String proxy;
        final String proxyBypass;
        final int flags;

        Session(String userAgent, int accessType, String proxy, String proxyBypass,
                int flags) {
            this.userAgent = userAgent;
            this.accessType = accessType;
            this.proxy = proxy;
            this.proxyBypass = proxyBypass;
            this.flags = flags;
        }
    }

    static final class Connection {
        final long session;
        final String serverName;
        final int port;

        Connection(long session, String serverName, int port) {
            this.session = session;
            this.serverName = serverName;
            this.port = port;
        }
    }

    static final class Request {
        final long connection;
        final String verb;
        final String objectName;
        final String version;
        final String referrer;
        final String[] acceptTypes;
        final int flags;
        final String directUrl;

        HttpURLConnection http;
        byte[] body = new byte[0];
        int statusCode;
        Map<String, List<String>> responseHeaders;
        byte[] responseBody = new byte[0];
        int position;
        boolean sent;
        boolean received;

        Request(long connection, String verb, String objectName, String version,
                String referrer, String[] acceptTypes, int flags, String directUrl) {
            this.connection = connection;
            this.verb = verb;
            this.objectName = objectName;
            this.version = version;
            this.referrer = referrer;
            this.acceptTypes = acceptTypes;
            this.flags = flags;
            this.directUrl = directUrl;
        }
    }

    public static long open(String userAgent, int accessType, String proxy,
                            String proxyBypass, int flags) {
        long handle = NEXT_HANDLE.incrementAndGet();
        SESSIONS.put(handle, new Session(valueOrEmpty(userAgent), accessType,
                valueOrEmpty(proxy), valueOrEmpty(proxyBypass), flags));
        return handle;
    }

    public static long connect(long session, String serverName, int port) {
        if (!SESSIONS.containsKey(session)) return 0;
        String server = valueOrEmpty(serverName);
        if (server.isEmpty()) return 0;
        long handle = NEXT_HANDLE.incrementAndGet();
        CONNECTIONS.put(handle, new Connection(session, server, port));
        return handle;
    }

    public static long openUrl(long session, String url, int flags) {
        if (!SESSIONS.containsKey(session)) return 0;
        String target = valueOrEmpty(url);
        if (target.isEmpty()) return 0;
        long handle = NEXT_HANDLE.incrementAndGet();
        REQUESTS.put(handle, new Request(0L, "GET", "", "", "", null, flags, target));
        return handle;
    }

    public static long openRequest(long connect, String verb, String objectName,
                                   String version, String referrer,
                                   String[] acceptTypes, int flags) {
        if (!CONNECTIONS.containsKey(connect)) return 0;
        long handle = NEXT_HANDLE.incrementAndGet();
        REQUESTS.put(handle, new Request(connect, valueOrEmpty(verb),
                valueOrEmpty(objectName), valueOrEmpty(version),
                valueOrEmpty(referrer), acceptTypes, flags, null));
        return handle;
    }

    public static boolean sendRequest(long requestHandle, String headers, byte[] optional) {
        Request request = REQUESTS.get(requestHandle);
        if (request == null) return false;
        request.body = optional != null ? optional : new byte[0];
        try {
            perform(request, valueOrEmpty(headers));
            return true;
        } catch (IOException | RuntimeException error) {
            LogUtils.e("ROTTR-HttpBridge",
                    "request failed: " + error.getClass().getSimpleName() + ": "
                            + error.getMessage());
            request.sent = false;
            request.received = false;
            request.responseBody = new byte[0];
            request.position = 0;
            return false;
        }
    }

    public static boolean receiveResponse(long requestHandle) {
        Request request = REQUESTS.get(requestHandle);
        if (request == null) return false;
        if (request.received) return true;
        if (!request.sent) {
            try {
                perform(request, "");
                return request.received;
            } catch (IOException | RuntimeException error) {
                LogUtils.e("ROTTR-HttpBridge",
                        "receive failed: " + error.getClass().getSimpleName() + ": "
                                + error.getMessage());
                return false;
            }
        }
        return request.received;
    }

    public static int queryDataAvailable(long requestHandle) {
        Request request = REQUESTS.get(requestHandle);
        if (request == null) return -1;
        if (!request.received) return 0;
        return Math.max(0, request.responseBody.length - request.position);
    }

    public static int readData(long requestHandle, byte[] buffer, int length) {
        Request request = REQUESTS.get(requestHandle);
        if (request == null) return -1;
        if (buffer == null || length <= 0) return 0;
        if (!request.received) return 0;
        int remaining = request.responseBody.length - request.position;
        if (remaining <= 0) return 0;
        int count = Math.min(Math.min(length, buffer.length), remaining);
        System.arraycopy(request.responseBody, request.position, buffer, 0, count);
        request.position += count;
        return count;
    }

    public static String queryHeaders(long requestHandle, int infoLevel,
                                      String headerName) {
        Request request = REQUESTS.get(requestHandle);
        if (request == null) return null;
        if (!request.received) return null;
        int level = infoLevel & ~WINHTTP_QUERY_FLAG_NUMBER;
        String name = valueOrEmpty(headerName);
        if (!name.isEmpty()) {
            return joinHeader(request.responseHeaders, name);
        }
        switch (level) {
            case WINHTTP_QUERY_STATUS_CODE:
                return Integer.toString(request.statusCode);
            case WINHTTP_QUERY_RAW_HEADERS:
            case WINHTTP_QUERY_RAW_HEADERS_CRLF:
                return rawHeaders(request);
            case 1:
                return joinHeader(request.responseHeaders, "Content-Type");
            case 5:
                return joinHeader(request.responseHeaders, "Content-Length");
            case 18:
                return Integer.toString(request.statusCode);
            default:
                return rawHeaders(request);
        }
    }

    public static boolean closeHandle(long handle) {
        Request request = REQUESTS.remove(handle);
        if (request != null) {
            if (request.http != null) request.http.disconnect();
            return true;
        }
        if (CONNECTIONS.remove(handle) != null) return true;
        return SESSIONS.remove(handle) != null;
    }

    private static void perform(Request request, String headers) throws IOException {
        URL url = new URL(buildUrl(request));
        HttpURLConnection http = (HttpURLConnection) url.openConnection();
        request.http = http;
        http.setConnectTimeout(CONNECT_TIMEOUT_MS);
        http.setReadTimeout(READ_TIMEOUT_MS);
        http.setInstanceFollowRedirects((request.flags & 0x00200000) == 0);
        http.setRequestMethod(request.verb.isEmpty() ? "GET" : request.verb);
        Session session = sessionFor(request);
        if (session != null && !session.userAgent.isEmpty())
            http.setRequestProperty("User-Agent", session.userAgent);
        if (!request.referrer.isEmpty())
            http.setRequestProperty("Referer", request.referrer);
        if (request.acceptTypes != null && request.acceptTypes.length > 0 &&
                !hasHeader(headers, "Accept")) {
            http.setRequestProperty("Accept", String.join(", ", request.acceptTypes));
        }
        applyHeaders(http, headers);
        if (request.body.length > 0) {
            http.setDoOutput(true);
            http.setFixedLengthStreamingMode(request.body.length);
            try (OutputStream output = http.getOutputStream()) {
                output.write(request.body);
            }
        }
        request.statusCode = http.getResponseCode();
        request.responseHeaders = http.getHeaderFields();
        InputStream input = request.statusCode >= 400 ? http.getErrorStream()
                : http.getInputStream();
        request.responseBody = readAll(input);
        request.position = 0;
        request.sent = true;
        request.received = true;
    }

    private static String buildUrl(Request request) throws IOException {
        if (request.directUrl != null && !request.directUrl.isEmpty())
            return request.directUrl;
        if (request.objectName.startsWith("http://") ||
                request.objectName.startsWith("https://"))
            return request.objectName;
        Connection connection = CONNECTIONS.get(request.connection);
        if (connection == null) throw new IOException("invalid connection handle");
        String scheme = (request.flags & WINHTTP_FLAG_SECURE) != 0 ? "https" : "http";
        boolean defaultPort = (("https".equals(scheme) && connection.port == 443) ||
                ("http".equals(scheme) && connection.port == 80));
        int port = connection.port;
        if (port == 0 || port == -1)
            port = "https".equals(scheme) ? 443 : 80;
        String path = request.objectName;
        if (path.isEmpty()) path = "/";
        if (!path.startsWith("/")) path = "/" + path;
        StringBuilder url = new StringBuilder();
        url.append(scheme).append("://").append(connection.serverName);
        if (!defaultPort) url.append(':').append(port);
        url.append(path);
        return url.toString();
    }

    private static Session sessionFor(Request request) {
        Connection connection = CONNECTIONS.get(request.connection);
        if (connection != null) return SESSIONS.get(connection.session);
        if (request.directUrl != null) {
            for (Session session : SESSIONS.values()) return session;
        }
        return null;
    }

    private static void applyHeaders(HttpURLConnection http, String headers) {
        if (headers.isEmpty()) return;
        for (String line : headers.split("\\r?\\n")) {
            String text = line.trim();
            if (text.isEmpty()) continue;
            int colon = text.indexOf(':');
            if (colon <= 0) continue;
            String name = text.substring(0, colon).trim();
            String value = text.substring(colon + 1).trim();
            if (!name.isEmpty() && !value.isEmpty())
                http.addRequestProperty(name, value);
        }
    }

    private static boolean hasHeader(String headers, String wanted) {
        if (headers == null || headers.isEmpty()) return false;
        for (String line : headers.split("\\r?\\n")) {
            int colon = line.indexOf(':');
            if (colon > 0 && wanted.equalsIgnoreCase(line.substring(0, colon).trim()))
                return true;
        }
        return false;
    }

    private static byte[] readAll(InputStream input) throws IOException {
        if (input == null) return new byte[0];
        try (InputStream stream = input;
             ByteArrayOutputStream output = new ByteArrayOutputStream()) {
            byte[] chunk = new byte[16384];
            int total = 0;
            int count;
            while ((count = stream.read(chunk)) > 0) {
                if (total + count > MAX_RESPONSE_BYTES)
                    throw new IOException("response exceeds " + MAX_RESPONSE_BYTES + " bytes");
                output.write(chunk, 0, count);
                total += count;
            }
            return output.toByteArray();
        }
    }

    private static String joinHeader(Map<String, List<String>> headers, String name) {
        if (headers == null) return null;
        for (Map.Entry<String, List<String>> entry : headers.entrySet()) {
            if (entry.getKey() != null &&
                    entry.getKey().toLowerCase(Locale.ROOT).equals(
                            name.toLowerCase(Locale.ROOT))) {
                List<String> values = entry.getValue();
                if (values == null || values.isEmpty()) return "";
                List<String> parts = new ArrayList<>();
                for (String value : values)
                    if (value != null) parts.add(value);
                return String.join(", ", parts);
            }
        }
        return null;
    }

    private static String rawHeaders(Request request) {
        StringBuilder text = new StringBuilder();
        text.append("HTTP/1.1 ").append(request.statusCode).append("\r\n");
        Map<String, List<String>> headers = request.responseHeaders;
        if (headers != null) {
            for (Map.Entry<String, List<String>> entry : headers.entrySet()) {
                String name = entry.getKey();
                if (name == null || entry.getValue() == null) continue;
                for (String value : entry.getValue()) {
                    if (value == null) continue;
                    text.append(name).append(": ").append(value).append("\r\n");
                }
            }
        }
        text.append("\r\n");
        return text.toString();
    }

    private static String valueOrEmpty(String value) {
        return value != null ? value : "";
    }
}
