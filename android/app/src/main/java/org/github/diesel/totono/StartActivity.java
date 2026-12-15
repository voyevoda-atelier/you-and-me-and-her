package org.github.diesel.totono;

import android.Manifest;
import android.app.Activity;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.Settings;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

/**
 * Launcher entry: makes sure the app may read the game's files before the
 * engine starts, then hands over to TotonoActivity (with the same extras).
 *
 * The game's archives stay where the player copied them (/sdcard/Totono), so
 * the app needs "all files access" (Android 11 and later) or the storage
 * permission (Android 10). SDLActivity starts SDL_main as soon as its surface
 * is ready, with no hook to hold it back; asking here, in a plain activity,
 * keeps the engine from looking for the files before access is granted.
 *
 * First launch: the settings page opens by itself; back from it, the game
 * starts if access was granted, otherwise a message with a button to open the
 * settings again is shown (the app is not closed).
 */
public class StartActivity extends Activity {
    private static final String ASKED = "asked";
    private static final int REQUEST_STORAGE = 1;

    private boolean asked;   // the settings page (or the permission dialog) was opened
    private boolean away;    // paused since then: back from it in onResume
    private TextView message;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        asked = savedInstanceState != null && savedInstanceState.getBoolean(ASKED);
        if (hasAccess()) {
            startGame();
            return;
        }
        setContentView(buildView());
        if (!asked) askForAccess();
        else showRefused();
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (isFinishing()) return;
        if (hasAccess()) startGame();
        else if (asked && away) showRefused();
    }

    @Override
    protected void onPause() {
        super.onPause();
        if (asked) away = true;
    }

    @Override
    protected void onSaveInstanceState(Bundle out) {
        super.onSaveInstanceState(out);
        out.putBoolean(ASKED, asked);
    }

    @Override
    public void onRequestPermissionsResult(int code, String[] permissions, int[] results) {
        super.onRequestPermissionsResult(code, permissions, results);
        if (code != REQUEST_STORAGE) return;
        if (hasAccess()) startGame();
        else showRefused();
    }

    private boolean hasAccess() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) return Environment.isExternalStorageManager();
        return checkSelfPermission(Manifest.permission.READ_EXTERNAL_STORAGE) == PackageManager.PERMISSION_GRANTED;
    }

    private void askForAccess() {
        asked = true;
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.R) {
            requestPermissions(new String[] {Manifest.permission.READ_EXTERNAL_STORAGE}, REQUEST_STORAGE);
            return;
        }
        try {
            startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                    Uri.parse("package:" + getPackageName())));
        } catch (Exception e) {
            startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
        }
    }

    private void startGame() {
        Intent game = new Intent(this, TotonoActivity.class);
        Intent from = getIntent();
        if (from != null && from.getExtras() != null) game.putExtras(from.getExtras());
        startActivity(game);
        finish();
        overridePendingTransition(0, 0);
    }

    private void showRefused() {
        if (message == null) return;
        message.setText("YOU and ME and HER reads the game's files where you copied them ("
                + TotonoActivity.dataFolder(this, getIntent())
                + "): the .npk files, the patch folder and the game's .exe.\n\n"
                + "For that, it needs access to all files, which has not been granted. "
                + "Tap \"Open settings\" and allow this app to access all files; "
                + "the game starts when you come back.");
    }

    private ViewGroup buildView() {
        float dp = getResources().getDisplayMetrics().density;
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setGravity(Gravity.CENTER);
        int pad = (int) (32 * dp);
        box.setPadding(pad, pad, pad, pad);

        TextView title = new TextView(this);
        title.setText("YOU and ME and HER");
        title.setTextColor(Color.WHITE);
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 22);
        title.setGravity(Gravity.CENTER);
        box.addView(title);

        message = new TextView(this);
        message.setText("Waiting for access to the game's files…");
        message.setTextColor(Color.rgb(0xdd, 0xdd, 0xdd));
        message.setTextSize(TypedValue.COMPLEX_UNIT_SP, 16);
        message.setGravity(Gravity.CENTER);
        message.setMaxWidth((int) (560 * dp));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.topMargin = (int) (16 * dp);
        lp.bottomMargin = (int) (24 * dp);
        box.addView(message, lp);

        LinearLayout buttons = new LinearLayout(this);
        buttons.setOrientation(LinearLayout.HORIZONTAL);
        buttons.setGravity(Gravity.CENTER);
        Button settings = new Button(this);
        settings.setText("Open settings");
        settings.setOnClickListener(v -> askForAccess());
        buttons.addView(settings);
        Button quit = new Button(this);
        quit.setText("Quit");
        quit.setOnClickListener(v -> finishAndRemoveTask());
        LinearLayout.LayoutParams qp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        qp.leftMargin = (int) (16 * dp);
        buttons.addView(quit, qp);
        box.addView(buttons);

        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        scroll.setBackgroundColor(Color.BLACK);
        scroll.addView(box, new ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        return scroll;
    }
}
