package dev.wakamex.gesso;

import android.app.Activity;
import android.os.Build;
import android.view.WindowInsets;
import java.nio.charset.StandardCharsets;
import org.libsdl.app.SDLActivity;

// The on-screen keyboard, for gs_ui (src/gs_android.c): its height, which SDL's safe area leaves out,
// so that a field at the bottom of the window does not sit under it; and where it is to compose.
public final class Keyboard {
    // In pixels from the bottom of the window; 0 when it is hidden, or before Android 11, which has no
    // inset for it.
    public static int height(Activity activity) {
        if (Build.VERSION.SDK_INT < 30) return 0;
        WindowInsets insets = activity.getWindow().getDecorView().getRootWindowInsets();
        return insets == null ? 0 : insets.getInsets(WindowInsets.Type.ime()).bottom;
    }

    // Starts the keyboard's input again with the app's text around its cursor, in UTF-8, bytes start to
    // end of it selected (both the cursor, when nothing is).
    public static void restart(byte[] text, int start, int end) {
        String before = new String(text, 0, start, StandardCharsets.UTF_8), selected = new String(text, start, end - start, StandardCharsets.UTF_8);
        SDLActivity.restartTextInput(before + selected + new String(text, end, text.length - end, StandardCharsets.UTF_8), before.length(), before.length() + selected.length());
    }

    static native void heard(String line);

    // Each call the keyboard makes on SDL's input connection, with its text after it, to gs_android_keyboard_log.
    public static void watch() {
        SDLActivity.setKeyboardWatcher(new SDLActivity.KeyboardWatcher() {
            @Override
            public void call(String line) {
                heard(line);
            }
        });
    }
}
