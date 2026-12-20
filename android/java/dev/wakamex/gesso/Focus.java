package dev.wakamex.gesso;

import android.app.Activity;
import android.media.AudioAttributes;
import android.media.AudioFocusRequest;
import android.media.AudioManager;

// Audio focus, for gs_mix_focus (src/gs_mix.c): the app's sound holds it while it plays, as Android
// Auto and other car and Bluetooth hosts switch to the phone's sound only for the app that holds it.
// Other apps' sound pauses until it is given back.
public final class Focus {
    private static AudioFocusRequest request;

    public static boolean take(Activity activity) {
        if (request == null) {
            AudioAttributes attributes = new AudioAttributes.Builder()
                    .setUsage(AudioAttributes.USAGE_MEDIA)
                    .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH)
                    .build();
            request = new AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN_TRANSIENT)
                    .setAudioAttributes(attributes)
                    .build();
        }
        AudioManager audio = activity.getSystemService(AudioManager.class);
        return audio.requestAudioFocus(request) == AudioManager.AUDIOFOCUS_REQUEST_GRANTED;
    }

    public static void give(Activity activity) {
        if (request != null) activity.getSystemService(AudioManager.class).abandonAudioFocusRequest(request);
    }
}
