package com.github.ri0n.anykeep;

import android.content.Context;
import android.graphics.Rect;
import android.os.Build;
import android.view.View;
import android.view.ViewTreeObserver;
import android.view.WindowInsets;
import android.view.WindowInsetsAnimation;
import java.util.HashSet;
import java.util.List;
import java.util.Set;
import org.qtproject.qt.android.bindings.QtActivity;

public class AnyKeepActivity extends QtActivity {
    private View keyboardWindow;
    private ViewTreeObserver.OnPreDrawListener keyboardObserver;
    private long keyboardGeneration;
    private int lastKeyboardTop = Integer.MIN_VALUE;
    private final int[] keyboardWindowLocation = new int[2];
    private final Set<WindowInsetsAnimation> imeAnimations = new HashSet<>();
    private static native void nativeKeyboardTopChanged(long generation, int pixels);

    @Override
    public void onDestroy() {
        removeKeyboardObserver();
        super.onDestroy();
    }

    // Observe the actual Qt window without replacing Qt's own decor-view
    // listener, input connection or resize policy.
    public static void observeKeyboard(Context context, View view, long generation) {
        if (!(context instanceof AnyKeepActivity) || view == null)
            return;
        AnyKeepActivity activity = (AnyKeepActivity) context;
        activity.removeKeyboardObserver();
        activity.keyboardWindow = view;
        activity.keyboardGeneration = generation;
        activity.lastKeyboardTop = Integer.MIN_VALUE;
        activity.keyboardObserver = () -> {
            activity.reportKeyboardTop();
            return true;
        };
        view.getViewTreeObserver().addOnPreDrawListener(activity.keyboardObserver);
        if (Build.VERSION.SDK_INT >= 30)
            activity.observeKeyboardAnimation(view);
        activity.reportKeyboardTop();
    }

    public static void stopObservingKeyboard(Context context, long generation) {
        if (context instanceof AnyKeepActivity) {
            AnyKeepActivity activity = (AnyKeepActivity) context;
            if (activity.keyboardGeneration == generation)
                activity.removeKeyboardObserver();
        }
    }

    // API 30+ supplies the interpolated IME boundary in both directions. Put
    // the callback on the child QtWindow, not the decor view, so Qt keeps its
    // own cursor/input connection handling.
    @android.annotation.TargetApi(30)
    private void observeKeyboardAnimation(View view) {
        view.setWindowInsetsAnimationCallback(new WindowInsetsAnimation.Callback(
                WindowInsetsAnimation.Callback.DISPATCH_MODE_CONTINUE_ON_SUBTREE) {
            @Override
            public void onPrepare(WindowInsetsAnimation animation) {
                if ((animation.getTypeMask() & WindowInsets.Type.ime()) != 0)
                    imeAnimations.add(animation);
            }

            @Override
            public WindowInsets onProgress(WindowInsets insets,
                                            List<WindowInsetsAnimation> runningAnimations) {
                if (!imeAnimations.isEmpty()) {
                    // Visibility and root insets may already describe the end
                    // state; use interpolated IME geometry until Android ends
                    // the animation.
                    reportAnimatedKeyboardTop(insets.getInsets(WindowInsets.Type.ime()).bottom);
                }
                return insets;
            }

            @Override
            public void onEnd(WindowInsetsAnimation animation) {
                if (imeAnimations.remove(animation) && imeAnimations.isEmpty())
                    reportKeyboardTop();
            }
        });
    }

    @android.annotation.TargetApi(30)
    private void reportAnimatedKeyboardTop(int bottomInset) {
        View view = keyboardWindow;
        if (view == null || !view.isAttachedToWindow() || view.getHeight() <= 0)
            return;
        if (bottomInset <= 0) {
            publishKeyboardTop(-1);
            return;
        }
        view.getLocationOnScreen(keyboardWindowLocation);
        Rect bounds = getWindowManager().getCurrentWindowMetrics().getBounds();
        publishKeyboardTop(Math.max(0, bounds.bottom - bottomInset - keyboardWindowLocation[1]));
    }

    private void removeKeyboardObserver() {
        if (keyboardWindow != null && Build.VERSION.SDK_INT >= 30)
            keyboardWindow.setWindowInsetsAnimationCallback(null);
        imeAnimations.clear();
        if (keyboardWindow != null && keyboardObserver != null) {
            ViewTreeObserver observer = keyboardWindow.getViewTreeObserver();
            if (observer.isAlive())
                observer.removeOnPreDrawListener(keyboardObserver);
        }
        keyboardWindow = null;
        keyboardObserver = null;
    }

    private void reportKeyboardTop() {
        View view = keyboardWindow;
        if (view == null || !view.isAttachedToWindow() || view.getHeight() <= 0
                || !imeAnimations.isEmpty())
            return;
        if (Build.VERSION.SDK_INT >= 30) {
            WindowInsets insets = view.getRootWindowInsets();
            if (insets != null)
                reportAnimatedKeyboardTop(insets.isVisible(WindowInsets.Type.ime())
                    ? insets.getInsets(WindowInsets.Type.ime()).bottom : 0);
        } else {
            // API 28/29 cannot report per-frame animation geometry; the visible
            // frame still updates during the keyboard transition.
            Rect visible = new Rect();
            view.getWindowVisibleDisplayFrame(visible);
            view.getLocationOnScreen(keyboardWindowLocation);
            if (visible.isEmpty())
                return;
            WindowInsets insets = view.getRootWindowInsets();
            int navigationInset = insets == null ? 0 : insets.getStableInsetBottom();
            int top = visible.bottom - keyboardWindowLocation[1];
            // A normally visible system navigation bar is not an IME.
            // If adjustResize already resized the Qt view, its bottom is
            // also sufficient and no separate keyboard inset is necessary.
            publishKeyboardTop(view.getHeight() - top <= navigationInset ? -1 : Math.max(0, top));
        }
    }

    private void publishKeyboardTop(int top) {
        if (lastKeyboardTop != top) {
            lastKeyboardTop = top;
            nativeKeyboardTopChanged(keyboardGeneration, top);
        }
    }
}
