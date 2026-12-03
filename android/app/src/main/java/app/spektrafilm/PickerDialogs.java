// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 SpektraLens contributors. See NOTICE for upstream attribution.
package app.spektrafilm;

import android.animation.Animator;
import android.animation.AnimatorListenerAdapter;
import android.animation.ValueAnimator;
import android.app.Activity;
import android.app.Dialog;
import android.content.res.ColorStateList;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Rect;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.graphics.drawable.StateListDrawable;
import android.text.Editable;
import android.text.InputFilter;
import android.text.InputType;
import android.text.TextWatcher;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowManager;
import android.view.accessibility.AccessibilityNodeInfo;
import android.view.inputmethod.EditorInfo;
import android.widget.Button;
import android.widget.EditText;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.RadioButton;
import android.widget.ScrollView;
import android.widget.TextView;
import java.util.Locale;
import java.util.function.Consumer;
import java.util.function.Function;
import java.util.function.IntConsumer;
import java.util.regex.Pattern;

/** Shared parameter pickers (bottom-sheet style lists and text entry). */
final class PickerDialogs {
  enum Style { PLAIN, FORMAT, DESCRIPTION, HSL, DATE_COLOR, DATE_POSITION, LANGUAGE }
  enum LegacyList { OPTIONS, OPTIONS_WITH_CANCEL, RADIO }

  private static final int MATCH = ViewGroup.LayoutParams.MATCH_PARENT;
  private static final int WRAP = ViewGroup.LayoutParams.WRAP_CONTENT;
  private static final int[] HSL_COLORS = {
    0xffd64447, 0xffdf783a, 0xffba921c, 0xff4b9660,
    0xff33a7ae, 0xff4a78ca, 0xff8062bd, 0xffc24995
  };
  private static final int[] DATE_COLORS = {0xffff8f38, 0xfffff5e6};
  private static final Pattern DATE_TEXT = Pattern.compile("[0-9 ,.'’]*");
  private static final Pattern CAPTION_TEXT = Pattern.compile("[a-zA-Z0-9 ./-]*");

  private final Activity activity;
  private final Dialog dialog;
  private final TextView titleView;
  private final LinearLayout card, content, footer;
  private final ScrollView scroll;
  private final View scrim;
  private final ModalLayout modal;
  private final int accent = AppStyle.isLight() ? 0xffb52718 : 0xffff7664;
  private ValueAnimator modalAnim;
  private boolean modalDismissing;

  static Dialog choose(
      Activity activity, View anchor, String title, String[] options, int selected,
      Style style, LegacyList legacy, IntConsumer onSelect) {
    PickerDialogs picker = new PickerDialogs(activity, anchor, false);
    picker.setTitle((title));
    View selectedRow = null;
    for (int i = 0; i < options.length; i++) {
      int index = i;
      View row = picker.option(options[i], style, i, i == selected, true, () -> {
        picker.dialog.dismiss();
        onSelect.accept(index);
      });
      picker.addRow(row);
      if (i == selected) selectedRow = row;
    }
    picker.addAction(("取消"), false, picker.dialog::dismiss);
    picker.show();
    picker.scrollToRow(selectedRow);
    return picker.dialog;
  }

  static void editText(Activity activity, View anchor, boolean date, String value,
      Consumer<String> onApply) {
    PickerDialogs picker = new PickerDialogs(activity, anchor, true);
    picker.setTitle((date ? "日期文字" : "相纸文字"));
    picker.content.setPadding(picker.dp(20), picker.dp(4), picker.dp(20), picker.dp(10));
    int limit = date ? 24 : 42;
    Pattern allowed = date ? DATE_TEXT : CAPTION_TEXT;
    String hint = (date
        ? "支持数字、空格、撇号、句点和逗号"
        : "支持英文、数字、空格及 - . /");

    EditText input = new EditText(activity);
    input.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
    input.setSingleLine(true);
    AppStyle.field(input);
    input.setImeOptions(EditorInfo.IME_ACTION_DONE | EditorInfo.IME_FLAG_NO_EXTRACT_UI);
    input.setMinHeight(picker.dp(48));
    input.setText(value);
    input.setSelection(input.length());
    input.setFilters(new InputFilter[] {new InputFilter.LengthFilter(limit)});
    input.setId(View.generateViewId());
    picker.titleView.setLabelFor(input.getId());
    picker.content.addView(input, new LinearLayout.LayoutParams(MATCH, WRAP));

    LinearLayout notes = new LinearLayout(activity);
    notes.setBaselineAligned(false);
    notes.setPadding(0, picker.dp(7), 0, 0);
    TextView help = picker.text(hint, AppStyle.TYPE_LABEL, AppStyle.MUTED, AppStyle.FONT_REGULAR);
    help.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
    notes.addView(help, new LinearLayout.LayoutParams(0, WRAP, 1));
    TextView count = picker.text("", AppStyle.TYPE_LABEL, AppStyle.MUTED, AppStyle.FONT_MEDIUM);
    AppStyle.setNumericTypeface(count);
    LinearLayout.LayoutParams countParams = new LinearLayout.LayoutParams(WRAP, WRAP);
    countParams.setMarginStart(picker.dp(8));
    notes.addView(count, countParams);
    picker.content.addView(notes, new LinearLayout.LayoutParams(MATCH, WRAP));

    Runnable updateCount = () -> count.setText(
        String.format(Locale.getDefault(), "%d / %d", input.length(), limit));
    updateCount.run();
    input.addTextChangedListener(new TextWatcher() {
      @Override public void beforeTextChanged(CharSequence s, int start, int count, int after) {}
      @Override public void onTextChanged(CharSequence s, int start, int before, int count) {}
      @Override public void afterTextChanged(Editable editable) {
        updateCount.run();
        if (help.getCurrentTextColor() == picker.accent) {
          help.setText(hint);
          help.setTextColor(AppStyle.MUTED);
          AppStyle.field(input);
        }
      }
    });

    Runnable apply = () -> {
      String entered = input.getText().toString();
      if (entered.length() > limit || !allowed.matcher(entered).matches()) {
        help.setText(String.join("\n", ("请检查输入字符"), hint));
        help.setTextColor(picker.accent);
        GradientDrawable invalid = AppStyle.shape(activity, AppStyle.FIELD, AppStyle.R_SMALL, false);
        invalid.setStroke(picker.dp(1), picker.accent);
        input.setBackground(invalid);
        input.requestFocus();
        return;
      }
      String normalized = date
          ? entered.replace('’', '\'').replace(',', '.')
          : entered.toUpperCase(Locale.ROOT);
      picker.dialog.dismiss();
      onApply.accept(normalized);
    };
    picker.addAction(("取消"), false, picker.dialog::dismiss);
    picker.addAction(("应用"), true, apply);
    input.setOnEditorActionListener((field, action, event) -> {
      if (action != EditorInfo.IME_ACTION_DONE) return false;
      apply.run();
      return true;
    });
    picker.show(input);
  }

  static void editCardText(
      Activity activity, View anchor, String title, String hint, int limit, String value,
      Consumer<String> onApply) {
    PickerDialogs picker = new PickerDialogs(activity, anchor, true);
    picker.setTitle(title);
    picker.content.setPadding(picker.dp(20), picker.dp(4), picker.dp(20), picker.dp(10));

    EditText input = new EditText(activity);
    input.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
    input.setSingleLine(true);
    AppStyle.field(input);
    input.setImeOptions(EditorInfo.IME_ACTION_DONE | EditorInfo.IME_FLAG_NO_EXTRACT_UI);
    input.setMinHeight(picker.dp(48));
    input.setText(value == null ? "" : value);
    input.setSelection(input.length());
    input.setFilters(new InputFilter[] {new InputFilter.LengthFilter(limit)});
    input.setId(View.generateViewId());
    picker.titleView.setLabelFor(input.getId());
    picker.content.addView(input, new LinearLayout.LayoutParams(MATCH, WRAP));

    LinearLayout notes = new LinearLayout(activity);
    notes.setBaselineAligned(false);
    notes.setPadding(0, picker.dp(7), 0, 0);
    TextView help = picker.text(hint, AppStyle.TYPE_LABEL, AppStyle.MUTED, AppStyle.FONT_REGULAR);
    notes.addView(help, new LinearLayout.LayoutParams(0, WRAP, 1));
    TextView count = picker.text("", AppStyle.TYPE_LABEL, AppStyle.MUTED, AppStyle.FONT_MEDIUM);
    AppStyle.setNumericTypeface(count);
    LinearLayout.LayoutParams countParams = new LinearLayout.LayoutParams(WRAP, WRAP);
    countParams.setMarginStart(picker.dp(8));
    notes.addView(count, countParams);
    picker.content.addView(notes, new LinearLayout.LayoutParams(MATCH, WRAP));

    Runnable updateCount = () -> count.setText(
        String.format(Locale.getDefault(), "%d / %d", input.length(), limit));
    updateCount.run();
    input.addTextChangedListener(new TextWatcher() {
      @Override public void beforeTextChanged(CharSequence s, int start, int count, int after) {}
      @Override public void onTextChanged(CharSequence s, int start, int before, int count) {}
      @Override public void afterTextChanged(Editable editable) { updateCount.run(); }
    });

    Runnable apply = () -> {
      String entered = input.getText().toString().replace('\n', ' ').replace('\r', ' ').trim();
      if (entered.length() > limit) entered = entered.substring(0, limit);
      picker.dialog.dismiss();
      onApply.accept(entered);
    };
    picker.addAction("取消", false, picker.dialog::dismiss);
    picker.addAction("应用", true, apply);
    input.setOnEditorActionListener((field, action, event) -> {
      if (action != EditorInfo.IME_ACTION_DONE) return false;
      apply.run();
      return true;
    });
    picker.show(input);
  }

  static void licenses(Activity activity, View anchor, String[] names, Function<String, String> read) {
    PickerDialogs picker = new PickerDialogs(activity, anchor, false);
    picker.setTitle(("许可与署名"));
    for (String name : names) {
      picker.addRow(picker.option(name, Style.LANGUAGE, 0, false, false, () -> {
        String body = read.apply(name);
        if (body != null) {
          picker.dialog.dismiss();
          showLicense(activity, anchor, name, body, () -> licenses(activity, anchor, names, read));
        }
      }));
    }
    picker.addAction(("关闭弹窗").replace("关闭弹窗", "关闭"), false, picker.dialog::dismiss);
    picker.show();
  }

  private static void showLicense(
      Activity activity, View anchor, String name, String body, Runnable goBack) {
    PickerDialogs picker = new PickerDialogs(activity, anchor, false);
    picker.setTitle(name);
    picker.content.setPadding(picker.dp(20), picker.dp(4), picker.dp(20), picker.dp(12));
    picker.content.addView(picker.text(body, AppStyle.TYPE_BODY, AppStyle.INK, AppStyle.FONT_REGULAR),
        new LinearLayout.LayoutParams(MATCH, WRAP));
    picker.addAction(("返回"), false, () -> {
      picker.dialog.dismiss();
      goBack.run();
    });
    picker.show();
  }

  private PickerDialogs(Activity activity, View anchor, boolean textInput) {
    this.activity = activity;
    dialog =
        new Dialog(activity) {
          @Override
          public void dismiss() {
            dismissAnimated(() -> super.dismiss());
          }
        };
    dialog.requestWindowFeature(Window.FEATURE_NO_TITLE);
    dialog.setCanceledOnTouchOutside(true);

    card = column();
    card.setBackground(AppStyle.shape(activity, AppStyle.SURFACE, AppStyle.R_LARGE, true));
    card.setClipToOutline(true);
    card.setClickable(true);
    card.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
    titleView = text("", AppStyle.TYPE_HEADING, AppStyle.INK, AppStyle.FONT_SEMIBOLD);
    titleView.setAccessibilityHeading(true);
    titleView.setPadding(dp(20), dp(19), dp(20), dp(9));
    card.addView(titleView, new LinearLayout.LayoutParams(MATCH, WRAP));

    scroll = new ScrollView(activity);
    scroll.setClipToPadding(false);
    scroll.setOverScrollMode(View.OVER_SCROLL_IF_CONTENT_SCROLLS);
    scroll.setVerticalScrollBarEnabled(true);
    content = column();
    content.setPadding(dp(10), dp(4), dp(10), dp(4));
    scroll.addView(content, new ScrollView.LayoutParams(MATCH, WRAP));
    card.addView(scroll, new LinearLayout.LayoutParams(MATCH, 0, 1));

    footer = new LinearLayout(activity) {
      @Override protected void onMeasure(int widthSpec, int heightSpec) {
        int required = getPaddingLeft() + getPaddingRight();
        for (int i = 0; i < getChildCount(); i++) {
          View action = getChildAt(i);
          action.measure(MeasureSpec.UNSPECIFIED, MeasureSpec.UNSPECIFIED);
          required += action.getMeasuredWidth() + (i == 0 ? 0 : dp(4));
        }
        setOrientation(required > MeasureSpec.getSize(widthSpec) ? VERTICAL : HORIZONTAL);
        super.onMeasure(widthSpec, heightSpec);
      }
    };
    footer.setGravity(Gravity.END | Gravity.CENTER_VERTICAL);
    footer.setBaselineAligned(false);
    footer.setPadding(dp(12), dp(4), dp(12), dp(10));
    card.addView(footer, new LinearLayout.LayoutParams(MATCH, WRAP));

    scrim = new View(activity);
    scrim.setBackgroundColor(Color.BLACK);
    scrim.setAlpha(0f);
    scrim.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
    modal = new ModalLayout(activity, anchor, scrim, card, textInput);
    modal.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
    modal.setOnClickListener(v -> dialog.cancel());
    modal.setFocusableInTouchMode(true);
    dialog.setContentView(modal);
    Window window = dialog.getWindow();
    window.setWindowAnimations(0);
    window.setBackgroundDrawable(new ColorDrawable(Color.TRANSPARENT));
    window.clearFlags(WindowManager.LayoutParams.FLAG_DIM_BEHIND);
    window.setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE
        | (textInput
            ? WindowManager.LayoutParams.SOFT_INPUT_STATE_VISIBLE
            : WindowManager.LayoutParams.SOFT_INPUT_STATE_ALWAYS_HIDDEN));
    if (!textInput) window.addFlags(WindowManager.LayoutParams.FLAG_ALT_FOCUSABLE_IM);
    Haptics.install(window);
  }

  private void show() {
    show(null);
  }

  private void show(View initialFocus) {
    dialog.getWindow().setLayout(MATCH, MATCH);
    dialog.show();
    dialog.getWindow().setLayout(MATCH, MATCH);
    animateEnter();
    if (initialFocus != null) initialFocus.requestFocus();
    else modal.requestFocus();
  }

  private void animateEnter() {
    cancelModalAnim();
    modalDismissing = false;
    if (!AppMotion.enabled()) {
      scrim.setAlpha(AppStyle.DIM_AMOUNT);
      card.setAlpha(1f);
      card.setScaleX(1f);
      card.setScaleY(1f);
      return;
    }
    scrim.setAlpha(0f);
    card.setAlpha(0f);
    card.setScaleX(0.96f);
    card.setScaleY(0.96f);
    ValueAnimator anim = ValueAnimator.ofFloat(0f, 1f);
    anim.setDuration(AppMotion.DIALOG_ENTER_MS);
    anim.setInterpolator(AppMotion.PRECISION_OUT);
    anim.addUpdateListener(a -> {
      float t = (float) a.getAnimatedValue();
      scrim.setAlpha(AppStyle.DIM_AMOUNT * t);
      card.setAlpha(t);
      float s = 0.96f + 0.04f * t;
      card.setScaleX(s);
      card.setScaleY(s);
    });
    anim.addListener(new AnimatorListenerAdapter() {
      @Override public void onAnimationEnd(Animator animation) {
        if (modalAnim == animation) modalAnim = null;
      }
    });
    modalAnim = anim;
    anim.start();
  }

  private void dismissAnimated(Runnable finishDismiss) {
    if (modalDismissing) return;
    modalDismissing = true;
    cancelModalAnim();
    if (!AppMotion.enabled()
        || !modal.isAttachedToWindow()
        || activity.isFinishing()
        || activity.isDestroyed()) {
      finishDismiss.run();
      return;
    }
    final float startScrim = scrim.getAlpha();
    final float startAlpha = card.getAlpha();
    final float startScale = card.getScaleX();
    ValueAnimator anim = ValueAnimator.ofFloat(0f, 1f);
    anim.setDuration(AppMotion.DIALOG_EXIT_MS);
    anim.setInterpolator(AppMotion.ACCELERATE_OUT);
    anim.addUpdateListener(a -> {
      float t = (float) a.getAnimatedValue();
      scrim.setAlpha(startScrim * (1f - t));
      card.setAlpha(startAlpha * (1f - t));
      float s = startScale + (0.97f - startScale) * t;
      card.setScaleX(s);
      card.setScaleY(s);
    });
    anim.addListener(new AnimatorListenerAdapter() {
      private boolean finished;
      @Override public void onAnimationEnd(Animator animation) {
        if (finished) return;
        finished = true;
        if (modalAnim == animation) modalAnim = null;
        if (dialog.isShowing()) finishDismiss.run();
      }
    });
    modalAnim = anim;
    anim.start();
  }

  private void cancelModalAnim() {
    if (modalAnim != null) {
      modalAnim.cancel();
      modalAnim = null;
    }
  }

  private void setTitle(String title) {
    titleView.setText(title);
    dialog.setTitle(title);
  }

  private void addRow(View row) {
    LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(MATCH, WRAP);
    if (content.getChildCount() > 0) params.topMargin = dp(2);
    content.addView(row, params);
  }

  private void scrollToRow(View row) {
    if (row == null) return;
    scroll.post(() -> {
      int top = scroll.getScrollY();
      if (row.getTop() < top || row.getBottom() > top + scroll.getHeight()) {
        scroll.scrollTo(0, row.getTop());
      }
    });
  }

  private View option(String option, Style style, int index, boolean checked, boolean single,
      Runnable onPick) {
    String label = style == Style.LANGUAGE ? option : (option);
    String detail = "", value = "";
    if (style == Style.FORMAT) {
      int at = label.lastIndexOf(" · ");
      if (at >= 0) {
        value = label.substring(at + 3);
        label = label.substring(0, at);
      }
    } else if (style == Style.DESCRIPTION) {
      String[] parts = label.split(" · | — |：|: ", 2);
      label = parts[0];
      if (parts.length > 1) detail = parts[1];
    }
    LinearLayout row = new LinearLayout(activity);
    row.setGravity(Gravity.CENTER_VERTICAL);
    row.setBaselineAligned(false);
    row.setPadding(dp(10), dp(8), dp(10), dp(8));
    row.setMinimumHeight(dp(48));
    row.setBackground(rowBackground(checked));
    row.setOnClickListener(v -> onPick.run());
    row.setFocusable(true);

    if (style == Style.HSL || style == Style.DATE_COLOR) {
      View swatch = new View(activity);
      GradientDrawable dot = new GradientDrawable();
      dot.setShape(GradientDrawable.OVAL);
      dot.setColor((style == Style.HSL ? HSL_COLORS : DATE_COLORS)[index]);
      swatch.setBackground(dot);
      prependIcon(row, swatch, 16, 16);
    } else if (style == Style.DATE_POSITION) {
      prependIcon(row, cornerIcon(index, checked), 19, 15);
    }

    LinearLayout labels = column();
    labels.addView(text(label, AppStyle.TYPE_BODY, checked ? accent : AppStyle.INK,
        checked ? AppStyle.FONT_SEMIBOLD : AppStyle.FONT_MEDIUM));
    if (!detail.isEmpty()) {
      TextView description = text(detail, AppStyle.TYPE_LABEL, AppStyle.MUTED, AppStyle.FONT_REGULAR);
      description.setPadding(0, dp(2), 0, 0);
      labels.addView(description);
    }
    labels.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS);
    row.addView(labels, new LinearLayout.LayoutParams(0, WRAP, 1));
    if (!value.isEmpty()) {
      TextView measurement = text(value, AppStyle.TYPE_BODY, AppStyle.MUTED, AppStyle.FONT_MEDIUM);
      AppStyle.setNumericTypeface(measurement);
      measurement.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
      row.addView(measurement, trailingParams(WRAP, WRAP));
    }
    ImageView indicator = new ImageView(activity);
    indicator.setImageResource(single ? R.drawable.ic_material_check : R.drawable.ic_material_chevron_right);
    indicator.setColorFilter(single ? accent : AppStyle.MUTED);
    indicator.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
    indicator.setVisibility(single && !checked ? View.INVISIBLE : View.VISIBLE);
    row.addView(indicator, trailingParams(dp(20), dp(20)));
    row.setContentDescription(label + (value.isEmpty() ? "" : ", " + value)
        + (detail.isEmpty() ? "" : ". " + detail));
    row.setAccessibilityDelegate(new View.AccessibilityDelegate() {
      @Override public void onInitializeAccessibilityNodeInfo(View view, AccessibilityNodeInfo info) {
        super.onInitializeAccessibilityNodeInfo(view, info);
        info.setClassName(single ? RadioButton.class.getName() : Button.class.getName());
        info.setCheckable(single);
        info.setChecked(checked);
      }
    });
    return row;
  }

  private RippleDrawable rowBackground(boolean checked) {
    StateListDrawable fill = new StateListDrawable();
    GradientDrawable focus = AppStyle.shape(activity, AppStyle.CONTROL, AppStyle.R_SMALL, false);
    focus.setStroke(dp(1), accent);
    fill.addState(new int[] {android.R.attr.state_focused}, focus);
    fill.addState(new int[] {}, AppStyle.shape(activity,
        checked ? AppStyle.ACCENT_SOFT : Color.TRANSPARENT, AppStyle.R_SMALL, false));
    return new RippleDrawable(ColorStateList.valueOf(AppStyle.RIPPLE), fill,
        AppStyle.shape(activity, Color.WHITE, AppStyle.R_SMALL, false));
  }

  private View cornerIcon(int index, boolean checked) {
    return new View(activity) {
      private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
      @Override protected void onDraw(Canvas canvas) {
        float stroke = dp(1), inset = stroke / 2f;
        paint.setColor(AppStyle.MUTED);
        paint.setStrokeWidth(stroke);
        paint.setStyle(Paint.Style.STROKE);
        canvas.drawRoundRect(inset, inset, getWidth() - inset, getHeight() - inset,
            dp(3), dp(3), paint);
        paint.setStyle(Paint.Style.FILL);
        paint.setColor(checked ? accent : AppStyle.INK);
        canvas.drawCircle(index % 2 == 0 ? getWidth() - dp(4) : dp(4),
            index < 2 ? getHeight() - dp(4) : dp(4), dp(2), paint);
      }
    };
  }

  private void prependIcon(LinearLayout row, View icon, int width, int height) {
    icon.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
    LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(dp(width), dp(height));
    params.setMarginEnd(dp(10));
    row.addView(icon, params);
  }

  private LinearLayout.LayoutParams trailingParams(int width, int height) {
    LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(width, height);
    params.setMarginStart(dp(10));
    return params;
  }

  private void addAction(String label, boolean primary, Runnable run) {
    Button action = new Button(activity);
    AppStyle.pillAction(action, primary ? AppStyle.ON_PRIMARY : AppStyle.INK,
        primary ? AppStyle.PRIMARY : Color.TRANSPARENT);
    AppStyle.setTypeface(action, primary ? AppStyle.FONT_SEMIBOLD : AppStyle.FONT_MEDIUM);
    action.setText(label);
    action.setTextSize(14);
    action.setAllCaps(false);
    action.setSingleLine(false);
    action.setPadding(dp(16), dp(8), dp(16), dp(8));
    action.setMinHeight(dp(48));
    action.setMinimumHeight(dp(48));
    action.setMinWidth(dp(48));
    action.setMinimumWidth(dp(48));
    action.setOnClickListener(v -> run.run());
    LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(WRAP, WRAP);
    if (footer.getChildCount() > 0) params.setMarginStart(dp(4));
    footer.addView(action, params);
  }

  private TextView text(String value, int sp, int color, int weight) {
    TextView label = new TextView(activity);
    label.setText(value);
    label.setTextColor(color);
    label.setTextSize(sp);
    AppStyle.setTypeface(label, weight);
    return label;
  }

  private LinearLayout column() {
    LinearLayout column = new LinearLayout(activity);
    column.setOrientation(LinearLayout.VERTICAL);
    return column;
  }

  private int dp(float value) {
    return AppStyle.dp(activity, value);
  }

  /** Centers the card in the available app window, or its source pane at a physical hinge. */
  private static final class ModalLayout extends ViewGroup {
    private final Activity activity;
    private final View anchor, scrim, card;
    private final boolean textInput;
    private final Rect area = new Rect(), hinge = new Rect(), safeInsets = new Rect();
    private final int[] origin = new int[2], other = new int[2];
    private Runnable stopObserving;

    ModalLayout(Activity activity, View anchor, View scrim, View card, boolean textInput) {
      super(activity);
      this.activity = activity;
      this.anchor = anchor;
      this.scrim = scrim;
      this.card = card;
      this.textInput = textInput;
      addView(scrim);
      addView(card);
      setOnApplyWindowInsetsListener((v, insets) -> {
        if (android.os.Build.VERSION.SDK_INT >= 30) {
          android.graphics.Insets sys = insets.getInsets(
              android.view.WindowInsets.Type.systemBars()
                  | android.view.WindowInsets.Type.ime()
                  | android.view.WindowInsets.Type.displayCutout());
          safeInsets.set(sys.left, sys.top, sys.right, sys.bottom);
        } else {
          safeInsets.set(
              insets.getSystemWindowInsetLeft(),
              insets.getSystemWindowInsetTop(),
              insets.getSystemWindowInsetRight(),
              insets.getSystemWindowInsetBottom());
        }
        requestLayout();
        return insets;
      });
    }

    @Override protected void onAttachedToWindow() {
      super.onAttachedToWindow();
      requestApplyInsets();
      stopObserving = DialogHinge.observe(activity, value -> {
        hinge.set(value);
        requestLayout();
      });
    }

    @Override protected void onDetachedFromWindow() {
      if (stopObserving != null) stopObserving.run();
      stopObserving = null;
      super.onDetachedFromWindow();
    }

    @Override protected void onMeasure(int widthSpec, int heightSpec) {
      int width = MeasureSpec.getSize(widthSpec), height = MeasureSpec.getSize(heightSpec);
      scrim.measure(
          MeasureSpec.makeMeasureSpec(width, MeasureSpec.EXACTLY),
          MeasureSpec.makeMeasureSpec(height, MeasureSpec.EXACTLY));
      area.set(
          safeInsets.left,
          safeInsets.top,
          Math.max(safeInsets.left, width - safeInsets.right),
          Math.max(safeInsets.top, height - safeInsets.bottom));
      if (!hinge.isEmpty()) restrictToPane();
      int margin = AppStyle.dp(activity, 16);
      int maxWidth = AppStyle.dp(activity,
          FoldableLayout.alertDialogMaxDp(FoldableUi.windowWidthDp(activity), !textInput));
      int cardWidth = Math.max(0, Math.min(area.width() - 2 * margin, maxWidth));
      int cardHeight = Math.max(0, area.height() - 2 * margin);
      card.measure(MeasureSpec.makeMeasureSpec(cardWidth, MeasureSpec.EXACTLY),
          MeasureSpec.makeMeasureSpec(cardHeight, MeasureSpec.AT_MOST));
      setMeasuredDimension(width, height);
    }

    private void restrictToPane() {
      Rect split = new Rect(hinge);
      getLocationOnScreen(origin);
      activity.getWindow().getDecorView().getLocationOnScreen(other);
      split.offset(other[0] - origin[0], other[1] - origin[1]);
      if (!split.intersect(area)) return;
      boolean vertical = split.height() >= split.width();
      Rect first = new Rect(area), second = new Rect(area);
      if (vertical) {
        first.right = split.left;
        second.left = split.right;
      } else {
        first.bottom = split.top;
        second.top = split.bottom;
      }
      boolean before = vertical ? first.width() >= second.width() : first.height() >= second.height();
      if (anchor != null && anchor.isShown() && anchor.isAttachedToWindow()) {
        anchor.getLocationOnScreen(other);
        before = vertical
            ? other[0] - origin[0] + anchor.getWidth() / 2 < split.centerX()
            : other[1] - origin[1] + anchor.getHeight() / 2 < split.centerY();
      }
      if (first.isEmpty()) before = false;
      if (second.isEmpty()) before = true;
      Rect pane = before ? first : second;
      if (!pane.isEmpty()) area.set(pane);
    }

    @Override protected void onLayout(boolean changed, int left, int top, int right, int bottom) {
      scrim.layout(0, 0, right - left, bottom - top);
      int x = area.left + (area.width() - card.getMeasuredWidth()) / 2;
      int y = area.top + (area.height() - card.getMeasuredHeight()) / 2;
      card.layout(x, y, x + card.getMeasuredWidth(), y + card.getMeasuredHeight());
    }
  }
}
