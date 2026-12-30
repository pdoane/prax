package org.prax.app;

import android.content.Context;
import android.text.Editable;
import android.text.InputType;
import android.text.Selection;
import android.view.KeyCharacterMap;
import android.view.KeyEvent;
import android.view.SurfaceView;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.CursorAnchorInfo;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import android.view.inputmethod.InputMethodManager;

/**
 * The surface that the program draws, and the editor that the input method types into. The program holds the text that
 * is edited, so the input method sees only what it is composing, and what it commits goes to the program at once.
 */
final class ContentView extends SurfaceView {
    // The kinds of text, as AndroidText has them (app_android.cpp).
    static final int TEXT = 0;
    static final int COMPOSITION = 1;
    static final int COMPOSITION_END = 2;

    private boolean editing;
    private int kind;
    private int accent;                 // the dead key that the next key combines with, or 0

    ContentView(Context context) {
        super(context);
        setFocusable(true);
        setFocusableInTouchMode(true);
        setDefaultFocusHighlightEnabled(false);
    }

    /** Returns the character that a key press types in the keyboard's layout, whether or not Control or Meta is held,
     * or null if it types none. */
    String typed(KeyEvent event) {
        int character = event.getUnicodeChar(event.getMetaState() & ~(KeyEvent.META_CTRL_MASK | KeyEvent.META_META_MASK));
        if ((character & KeyCharacterMap.COMBINING_ACCENT) != 0) {
            accent = character & KeyCharacterMap.COMBINING_ACCENT_MASK;
            return null;
        }
        if (character == 0) {
            return null;
        }
        if (accent != 0) {
            int combined = KeyCharacterMap.getDeadChar(accent, character);
            accent = 0;
            character = combined != 0 ? combined : character;
        }
        if (Character.isISOControl(character)) {
            return null;
        }
        return new String(Character.toChars(character));
    }

    /** Says whether text is being edited, which shows the on-screen keyboard, its kind, and where its caret is. */
    void setTextInput(boolean nowEditing, int nowKind, float left, float top, float right, float bottom) {
        InputMethodManager methods = getContext().getSystemService(InputMethodManager.class);
        boolean restart = nowEditing && (!editing || nowKind != kind);
        boolean hide = editing && !nowEditing;
        editing = nowEditing;
        kind = nowKind;
        if (hide) {
            methods.hideSoftInputFromWindow(getWindowToken(), 0);
            methods.restartInput(this);
            return;
        }
        if (restart) {
            requestFocus();
            methods.restartInput(this);
            methods.showSoftInput(this, 0);
        }
        if (editing) {
            android.graphics.Matrix matrix = new android.graphics.Matrix();
            int[] origin = new int[2];
            getLocationOnScreen(origin);
            matrix.setTranslate(origin[0], origin[1]);
            methods.updateCursorAnchorInfo(this, new CursorAnchorInfo.Builder()
                    .setMatrix(matrix)
                    .setInsertionMarkerLocation(left, top, bottom, bottom, CursorAnchorInfo.FLAG_HAS_VISIBLE_REGION)
                    .build());
        }
    }

    @Override
    public boolean onCheckIsTextEditor() {
        return editing;
    }

    @Override
    public InputConnection onCreateInputConnection(EditorInfo info) {
        if (!editing) {
            return null;
        }
        info.inputType = inputType(kind);
        info.imeOptions = EditorInfo.IME_FLAG_NO_FULLSCREEN | EditorInfo.IME_FLAG_NO_EXTRACT_UI
                | (kind == 7 ? EditorInfo.IME_ACTION_SEARCH : EditorInfo.IME_ACTION_NONE);
        info.initialSelStart = 0;
        info.initialSelEnd = 0;
        return new Connection(this);
    }

    /** Returns the input type of a PrAppTextInputKind. */
    private static int inputType(int kind) {
        int text = InputType.TYPE_CLASS_TEXT;
        switch (kind) {
            case 1: return text | InputType.TYPE_TEXT_VARIATION_PASSWORD;
            case 2: return InputType.TYPE_CLASS_NUMBER;
            case 3: return InputType.TYPE_CLASS_NUMBER | InputType.TYPE_NUMBER_FLAG_DECIMAL
                    | InputType.TYPE_NUMBER_FLAG_SIGNED;
            case 4: return InputType.TYPE_CLASS_PHONE;
            case 5: return text | InputType.TYPE_TEXT_VARIATION_EMAIL_ADDRESS;
            case 6: return text | InputType.TYPE_TEXT_VARIATION_URI;
            case 8: return InputType.TYPE_CLASS_NUMBER;
            default: return text | InputType.TYPE_TEXT_FLAG_AUTO_CORRECT | InputType.TYPE_TEXT_FLAG_MULTI_LINE;
        }
    }

    /** What the input method calls. The base class edits the composition in its Editable. */
    private static final class Connection extends BaseInputConnection {
        private final ContentView view;

        Connection(ContentView view) {
            super(view, true);
            this.view = view;
        }

        @Override
        public boolean setComposingText(CharSequence text, int cursor) {
            super.setComposingText(text, cursor);
            Editable editable = getEditable();
            int start = Math.max(0, getComposingSpanStart(editable));
            int from = Math.max(0, Selection.getSelectionStart(editable) - start);
            int to = Math.max(0, Selection.getSelectionEnd(editable) - start);
            PraxActivity.nativeText(COMPOSITION, text.toString(), Math.min(from, text.length()),
                    Math.min(to, text.length()));
            return true;
        }

        @Override
        public boolean commitText(CharSequence text, int cursor) {
            // The text replaces the composition.
            commit(text);
            return true;
        }

        @Override
        public boolean finishComposingText() {
            Editable editable = getEditable();
            if (composing()) {
                commit(editable.subSequence(getComposingSpanStart(editable), getComposingSpanEnd(editable))
                        .toString());
            }
            return true;
        }

        @Override
        public boolean deleteSurroundingText(int before, int after) {
            for (int i = 0; i < before; ++i) {
                press(KeyEvent.KEYCODE_DEL);
            }
            for (int i = 0; i < after; ++i) {
                press(KeyEvent.KEYCODE_FORWARD_DEL);
            }
            return true;
        }

        @Override
        public boolean deleteSurroundingTextInCodePoints(int before, int after) {
            return deleteSurroundingText(before, after);
        }

        @Override
        public boolean performEditorAction(int action) {
            press(KeyEvent.KEYCODE_ENTER);
            return true;
        }

        @Override
        public boolean sendKeyEvent(KeyEvent event) {
            return ((PraxActivity) view.getContext()).key(event) || super.sendKeyEvent(event);
        }

        private boolean composing() {
            return getComposingSpanStart(getEditable()) >= 0;
        }

        // Ends the composition, if there is one, with the text that it commits, and types the text.
        private void commit(CharSequence text) {
            if (composing()) {
                PraxActivity.nativeText(COMPOSITION_END, text.toString(), 0, 0);
            }
            removeComposingSpans(getEditable());
            getEditable().clear();
            type(text);
        }

        // A line break is the Enter key, as from a keyboard.
        private void type(CharSequence text) {
            if ("\n".contentEquals(text)) {
                press(KeyEvent.KEYCODE_ENTER);
            } else if (text.length() != 0) {
                PraxActivity.nativeText(TEXT, text.toString(), 0, 0);
            }
        }

        private void press(int code) {
            ((PraxActivity) view.getContext()).press(code);
        }
    }
}
