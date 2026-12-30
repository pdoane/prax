package org.prax.embed;

import android.app.Activity;
import android.os.Bundle;
import android.view.Gravity;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;

/** An application's own activity, which has a view of Prax's among Android's. Either may change the count. */
public final class EmbedActivity extends Activity {
    private PraxView prax;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        LinearLayout page = new LinearLayout(this);
        page.setOrientation(LinearLayout.VERTICAL);
        page.setGravity(Gravity.CENTER_HORIZONTAL);
        page.setFitsSystemWindows(true);

        TextView title = new TextView(this);
        title.setText("Android's own views");
        TextView count = new TextView(this);
        Button reset = new Button(this);
        reset.setText("Reset from Android");

        prax = new PraxView(this, value -> count.setText("Android reads " + value));
        reset.setOnClickListener(view -> prax.setCount(0));

        page.addView(title);
        page.addView(prax, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1));
        page.addView(count);
        page.addView(reset);
        setContentView(page);
    }

    @Override
    protected void onDestroy() {
        prax.close();
        super.onDestroy();
    }
}
