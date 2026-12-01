package org.scrip.app;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.view.KeyEvent;

/** Handles notification actions and media keys routed to an inactive session. */
public final class MediaControlReceiver extends BroadcastReceiver {
    @Override public void onReceive(Context context, Intent intent) {
        if ("org.scrip.app.MEDIA_CONTROL".equals(intent.getAction())) {
            int action = intent.getIntExtra("control", 0);
            if ((action == 4 || (action == 0 && !MediaBridge.active)) && MediaBridge.ready)
                PlaybackService.requestMediaPlay(context);
            else MediaBridge.dispatch(context, action, 0);
        } else if (Intent.ACTION_MEDIA_BUTTON.equals(intent.getAction())) {
            KeyEvent event = mediaKey(intent);
            if (event != null && event.getAction() == KeyEvent.ACTION_DOWN && event.getRepeatCount() == 0 &&
                (event.getKeyCode() == KeyEvent.KEYCODE_MEDIA_PLAY || isToggleKey(event.getKeyCode())) &&
                !MediaBridge.active)
                PlaybackService.requestMediaPlay(context);
        }
    }
    @SuppressWarnings("deprecation")
    static KeyEvent mediaKey(Intent intent) {
        if (android.os.Build.VERSION.SDK_INT >= 33)
            return intent.getParcelableExtra(Intent.EXTRA_KEY_EVENT, KeyEvent.class);
        return intent.getParcelableExtra(Intent.EXTRA_KEY_EVENT);
    }
    static boolean isToggleKey(int key) {
        return key == KeyEvent.KEYCODE_MEDIA_PLAY_PAUSE || key == KeyEvent.KEYCODE_HEADSETHOOK;
    }
}
