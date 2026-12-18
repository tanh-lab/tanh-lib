// SPDX-License-Identifier: Apache-2.0
package tanhlab.tanhlib.ui;

import android.app.Activity;
import android.app.AlertDialog;
import android.app.Fragment;
import android.content.ContentResolver;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.provider.OpenableColumns;
import android.view.ViewGroup;
import android.webkit.*;
import java.io.*;
import java.lang.ref.WeakReference;
import java.nio.charset.StandardCharsets;
import java.util.*;
import java.util.concurrent.Executors;
import org.json.JSONObject;

/** JNI entry points. Register on the UI thread after loading the native library. */
@SuppressWarnings("deprecation")
public final class UiBridge {
    private static WeakReference<Activity> current = new WeakReference<>(null);
    private static final Handler ui = new Handler(Looper.getMainLooper());
    private static final java.util.concurrent.Executor io = Executors.newSingleThreadExecutor();
    private static native void tick(long token);
    private static native void picked(long token, String[] files);
    private static native byte[][] fetch(long token, String path);
    private static native String invoke(long token, String name, String json);

    static String[] init(Activity activity) {
        current = new WeakReference<>(activity);
        return new String[]{activity.getFilesDir().getPath(), activity.getCacheDir().getPath()};
    }

    static boolean post(long token, int delay) {
        return ui.postDelayed(() -> tick(token), delay);
    }

    static boolean message(String title, String text) {
        Activity a = current.get();
        if (a == null || a.isFinishing() || a.isDestroyed()) return false;
        new AlertDialog.Builder(a).setTitle(title).setMessage(text)
            .setPositiveButton(android.R.string.ok, null).show();
        return true;
    }

    static boolean choose(long token, String title, String path, boolean multiple, String[] extensions) {
        Activity a = current.get();
        if (a == null || a.isFinishing() || a.isDestroyed() || (android.os.Build.VERSION.SDK_INT >= 26 && a.getFragmentManager().isStateSaved())) return false;
        Picker picker = new Picker();
        picker.token = token;
        picker.source = path.isEmpty() ? null : new File(path);
        if (picker.source != null && !picker.source.isFile()) return false;
        Intent intent = new Intent(picker.source == null ? Intent.ACTION_OPEN_DOCUMENT : Intent.ACTION_CREATE_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.putExtra(Intent.EXTRA_ALLOW_MULTIPLE, multiple);
        Set<String> types = new HashSet<>();
        for (String ext : extensions) {
            String type = MimeTypeMap.getSingleton().getMimeTypeFromExtension(ext.toLowerCase(Locale.ROOT));
            if (type == null) { types.clear(); break; }
            types.add(type);
        }
        intent.setType(types.size() == 1 ? types.iterator().next() : "*/*");
        if (types.size() > 1) intent.putExtra(Intent.EXTRA_MIME_TYPES, types.toArray(new String[0]));
        if (picker.source != null) intent.putExtra(Intent.EXTRA_TITLE, picker.source.getName());
        a.getFragmentManager().beginTransaction().add(picker, "thl-picker-" + token).commitNow();
        try {
            picker.startActivityForResult(Intent.createChooser(intent, title), 1);
            return true;
        } catch (RuntimeException ex) {
            picker.token = 0;
            picker.remove();
            return false;
        }
    }

    private static void copy(InputStream input, OutputStream output) throws IOException {
        try (InputStream in = input; OutputStream out = output) {
            if (in == null || out == null) throw new IOException("Provider unavailable");
            byte[] buf = new byte[65536];
            int n;
            while ((n = in.read(buf)) != -1) out.write(buf, 0, n);
        }
    }

    public static final class Picker extends Fragment {
        long token;
        File source;
        @Override public void onCreate(Bundle state) {
            super.onCreate(state);
            setRetainInstance(true);
        }
        void remove() {
            if (isAdded()) getFragmentManager().beginTransaction().remove(this).commitAllowingStateLoss();
        }
        @Override public void onDestroy() {
            if (token != 0) picked(token, new String[0]);
            super.onDestroy();
        }
        @Override public void onActivityResult(int request, int result, Intent data) {
            final long id = token;
            token = 0;
            Activity activity = getActivity();
            remove();
            if (id == 0) return;
            if (activity == null || result != Activity.RESULT_OK || data == null) {
                picked(id, new String[0]);
                return;
            }
            ContentResolver resolver = activity.getContentResolver();
            File cache = activity.getCacheDir();
            io.execute(() -> {
                List<String> paths = new ArrayList<>();
                try {
                    int count = data.getClipData() == null ? 1 : data.getClipData().getItemCount();
                    for (int i = 0; i < count; ++i) {
                        Uri uri = data.getClipData() == null ? data.getData() : data.getClipData().getItemAt(i).getUri();
                        if (uri == null || !"content".equals(uri.getScheme())) continue;
                        if (source != null) {
                            try (InputStream in = new FileInputStream(source)) {
                                copy(in, resolver.openOutputStream(uri, "wt"));
                            }
                            paths.add(source.getPath());
                            break;
                        }
                        String name = "document";
                        try (Cursor c = resolver.query(uri, new String[]{OpenableColumns.DISPLAY_NAME}, null, null, null)) {
                            if (c != null && c.moveToFirst() && !c.isNull(0)) name = new File(c.getString(0)).getName();
                        }
                        if (name.isEmpty() || name.equals(".") || name.equals("..")) continue;
                        File folder = new File(cache, UUID.randomUUID().toString());
                        if (!folder.mkdir()) continue;
                        File file = new File(folder, name);
                        try (InputStream in = resolver.openInputStream(uri)) {
                            copy(in, new FileOutputStream(file));
                        } catch (IOException | RuntimeException e) {
                            file.delete();
                            folder.delete();
                            continue;
                        }
                        paths.add(file.getPath());
                    }
                } catch (IOException | RuntimeException ignored) {}
                ui.post(() -> picked(id, paths.toArray(new String[0])));
            });
        }
    }

    private static final String ORIGIN = "https://tanh.invalid/";
    static WebView create(long id, String[] keys) {
        Activity a = current.get();
        if (a == null || a.isDestroyed()) return null;
        WebView view = new WebView(a);
        WebSettings settings = view.getSettings();
        settings.setAllowFileAccess(false);
        settings.setAllowContentAccess(false);
        settings.setBlockNetworkLoads(true);
        settings.setJavaScriptEnabled(true);
        StringBuilder script = new StringBuilder("<script>");
        for (String key : keys) {
            String literal = JSONObject.quote(key).replace("<", "\\u003c");
            script.append("(k=>window[k]=async(...a)=>JSON.parse(prompt(k,JSON.stringify(a))))(")
                  .append(literal).append(");");
        }
        script.append("</script>");
        view.setWebChromeClient(new WebChromeClient() {
            @Override public boolean onJsPrompt(WebView v, String url, String key, String json, JsPromptResult result) {
                if (url == null || !url.startsWith(ORIGIN) || json == null) { result.cancel(); return true; }
                String reply = invoke(id, key, json);
                if (reply == null) result.cancel(); else result.confirm(reply);
                return true;
            }
        });
        view.setWebViewClient(new WebViewClient() {
            @Override public boolean shouldOverrideUrlLoading(WebView v, WebResourceRequest r) {
                return !r.getUrl().toString().startsWith(ORIGIN);
            }
            @Override public WebResourceResponse shouldInterceptRequest(WebView v, WebResourceRequest r) {
                Uri uri = r.getUrl();
                byte[][] res = uri.toString().startsWith(ORIGIN) ? fetch(id, uri.getPath()) : null;
                if (res == null) return new WebResourceResponse("text/plain", "utf-8", 404, "Missing", null, null);
                String mime = new String(res[0], StandardCharsets.UTF_8);
                byte[] bytes = res[1];
                if ("text/html".equals(mime)) {
                    String html = new String(bytes, StandardCharsets.UTF_8);
                    int head = html.toLowerCase(Locale.ROOT).indexOf("<head>");
                    int offset = head < 0 ? 0 : head + 6;
                    bytes = (html.substring(0, offset) + script + html.substring(offset)).getBytes(StandardCharsets.UTF_8);
                }
                return new WebResourceResponse(mime, mime.startsWith("text/") ? "utf-8" : null, new ByteArrayInputStream(bytes));
            }
        });
        view.loadUrl(ORIGIN);
        return view;
    }
    static void evaluate(WebView view, String code) { view.evaluateJavascript(code, null); }
    static void detach(WebView view) {
        if (view.getParent() instanceof ViewGroup) ((ViewGroup)view.getParent()).removeView(view);
    }
    static void attach(WebView view, ViewGroup parent) {
        detach(view);
        parent.addView(view, -1, -1);
    }
    static void resize(WebView view, int width, int height) {
        view.setLayoutParams(new ViewGroup.LayoutParams(width, height));
    }
    static void show(WebView view, boolean show) { view.setVisibility(show ? WebView.VISIBLE : WebView.GONE); }
    static void destroy(WebView view) { detach(view); view.destroy(); }
}
