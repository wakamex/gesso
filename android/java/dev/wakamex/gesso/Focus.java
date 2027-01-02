package dev.wakamex.gesso;

import android.app.Activity;
import android.database.Cursor;
import android.media.AudioAttributes;
import android.media.AudioDeviceInfo;
import android.media.AudioFocusRequest;
import android.media.AudioManager;
import android.net.Uri;
import android.os.Build;

// Audio focus, for gs_mix_focus (src/gs_mix.c): the app's sound holds it while it plays. Other apps'
// sound pauses until it is given back. In the car it is asked for whole, as music apps do: Android Auto
// passes the kind on, and a car may answer focus taken for a while by playing navigation's sound alone.
public final class Focus {
    private static final AudioAttributes SPEECH = new AudioAttributes.Builder()
            .setUsage(AudioAttributes.USAGE_MEDIA)
            .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH)
            .build();
    private static AudioFocusRequest request;

    public static boolean take(Activity activity, boolean whole) {
        give(activity);
        request = new AudioFocusRequest.Builder(whole ? AudioManager.AUDIOFOCUS_GAIN : AudioManager.AUDIOFOCUS_GAIN_TRANSIENT)
                .setAudioAttributes(SPEECH)
                .build();
        if (activity.getSystemService(AudioManager.class).requestAudioFocus(request) == AudioManager.AUDIOFOCUS_REQUEST_GRANTED) return true;
        request = null;
        return false;
    }

    public static void give(Activity activity) {
        if (request != null) activity.getSystemService(AudioManager.class).abandonAudioFocusRequest(request);
        request = null;
    }

    // Whether the phone is connected to a car through Android Auto, or is the car's own computer: what
    // androidx's CarConnection asks. The app's manifest names the provider in its queries.
    public static boolean inCar(Activity activity) {
        Uri uri = Uri.parse("content://androidx.car.app.connection");
        try (Cursor c = activity.getContentResolver().query(uri, new String[] { "CarConnectionState" }, null, null, null)) {
            int column = c == null ? -1 : c.getColumnIndex("CarConnectionState");
            return column >= 0 && c.moveToNext() && c.getInt(column) != 0;
        } catch (Exception e) {  // (no Android Auto on the phone, or one that does not say)
            return false;
        }
    }

    // Where the app's sound goes now: AudioDeviceInfo's types, such as 2 (the speaker), 8 (Bluetooth) or 25 (a car's).
    public static String route(Activity activity) {
        if (Build.VERSION.SDK_INT < 33) return "";
        StringBuilder out = new StringBuilder();
        for (AudioDeviceInfo d : activity.getSystemService(AudioManager.class).getAudioDevicesForAttributes(SPEECH))
            out.append(out.length() > 0 ? " " : "").append(d.getType());
        return out.toString();
    }
}
