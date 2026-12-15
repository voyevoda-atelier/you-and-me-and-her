package org.github.diesel.totono;

import android.content.Context;
import android.content.Intent;
import android.os.Environment;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

import org.libsdl.app.SDLActivity;

/**
 * Starts the Diesel engine (libmain.so) on the game's data. Started by
 * StartActivity once the app may read the game's files.
 *
 * Game folder, first found: the intent extra "data"; the first line of
 * data-path.txt in the app's external files folder
 * (Android/data/org.github.diesel.totono/files/); /sdcard/Totono.
 * Saves: the app's private files folder (files/saves/1.00).
 * The extra "args" adds engine options (separated by spaces), for tests.
 */
public class TotonoActivity extends SDLActivity {
    @Override
    protected String[] getLibraries() {
        return new String[] {"SDL3", "main"};
    }

    @Override
    protected String[] getArguments() {
        List<String> args = new ArrayList<>();
        args.add(dataFolder(this, getIntent()));
        args.add("--save");
        args.add(new File(getFilesDir(), "saves/1.00").getAbsolutePath());
        Intent i = getIntent();
        String extra = i != null ? i.getStringExtra("args") : null;
        if (extra != null && !extra.trim().isEmpty()) args.addAll(Arrays.asList(extra.trim().split("\\s+")));
        return args.toArray(new String[0]);
    }

    /**
     * The game closed itself (ExitGame, as its quit button does): the
     * engine's main() returned and SDL finished this activity. SDL will not
     * start main() again in the same process (a new launch would only exit in
     * onCreate), so the process ends here and the next launch starts afresh.
     */
    @Override
    protected void onDestroy() {
        super.onDestroy();
        if (mSDLMainFinished) System.exit(0);
    }

    static String dataFolder(Context context, Intent i) {
        String data = i != null ? i.getStringExtra("data") : null;
        if (data != null && !data.isEmpty()) return data;
        File ext = context.getExternalFilesDir(null);
        if (ext != null) {
            File f = new File(ext, "data-path.txt");
            if (f.isFile()) {
                try (BufferedReader r = new BufferedReader(new FileReader(f))) {
                    String line = r.readLine();
                    if (line != null && !line.trim().isEmpty()) return line.trim();
                } catch (Exception ignored) {
                }
            }
        }
        return new File(Environment.getExternalStorageDirectory(), "Totono").getAbsolutePath();
    }
}
